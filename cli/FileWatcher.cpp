#include "FileWatcher.h"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include <efsw/efsw.hpp>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    // Collects unique parent directories of watched files (and watched
    // directories themselves) to receive creation/rename/modify notifications.
    std::vector<fs::path> watchDirectories(const std::vector<fs::path>& roots,
        const std::vector<fs::path>& expandedFiles)
    {
        std::set<fs::path> dirs;
        std::error_code ec;
        for (const auto& r : roots) {
            if (fs::is_directory(r, ec))
                dirs.insert(r);
            else if (r.has_parent_path() && fs::is_directory(r.parent_path(), ec))
                dirs.insert(r.parent_path());
        }
        for (const auto& f : expandedFiles) {
            if (f.has_parent_path() && fs::is_directory(f.parent_path(), ec))
                dirs.insert(f.parent_path());
        }
        return { dirs.begin(), dirs.end() };
    }

    // efsw takes UTF-8 on every platform; path::string() is the ANSI code
    // page on Windows.
    std::string utf8(const fs::path& p)
    {
        auto u8 = p.u8string();
        return { u8.begin(), u8.end() };
    }

    // Wakes waitForChange when anything happens in a watched directory.
    // Events say only "look again": the snapshot diff decides what changed,
    // so a missed or spurious event costs at most one poll interval.
    class NativeWaiter final : public efsw::FileWatchListener {
    public:
        NativeWaiter(const std::vector<fs::path>& roots, const std::vector<fs::path>& files)
        {
            // Directories beyond this are left to polling.
            constexpr std::size_t kMaxWatches = 256;
            std::size_t added = 0;
            for (const auto& dir : watchDirectories(roots, files)) {
                if (added >= kMaxWatches)
                    break;
                if (m_watcher.addWatch(utf8(dir), this, false) > 0)
                    ++added;
            }
            m_ready = added > 0;
            if (m_ready)
                m_watcher.watch();
        }

        bool ready() const noexcept { return m_ready; }

        // Called on efsw's thread.
        void handleFileAction(efsw::WatchID, const std::string&, const std::string&, efsw::Action,
            const std::string&) override
        {
            wake();
        }

        void wake()
        {
            {
                std::lock_guard lock(m_mutex);
                m_signalled = true;
            }
            m_cv.notify_all();
        }

        // Waits up to `timeout` for a filesystem event or wake().
        void wait(std::chrono::milliseconds timeout)
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait_for(lock, timeout, [this] { return m_signalled; });
            m_signalled = false;
        }

    private:
        std::mutex m_mutex;
        std::condition_variable m_cv;
        bool m_signalled = false;
        bool m_ready = false;
        // Last: destroyed first, which stops efsw's thread before the
        // members its callbacks use go away.
        efsw::FileWatcher m_watcher;
    };

} // namespace

FileWatcher::FileWatcher(std::chrono::milliseconds pollInterval,
    std::chrono::milliseconds quietPeriod)
    : m_pollInterval(pollInterval)
    , m_quietPeriod(quietPeriod)
{
}

void FileWatcher::setWatchSet(std::vector<fs::path> paths, Exclusion exclude)
{
    std::lock_guard lock(m_mutex);
    m_watchSet = std::move(paths);
    m_exclude = std::move(exclude);
}

std::vector<FileWatcher::Entry> FileWatcher::captureBaseline() const
{
    return snapshot(expandedWatchSet());
}

std::vector<fs::path> FileWatcher::expandedWatchSet() const
{
    std::vector<fs::path> roots;
    Exclusion exclude;
    {
        std::lock_guard lock(m_mutex);
        roots = m_watchSet;
        exclude = m_exclude;
    }
    std::vector<fs::path> files;
    for (const auto& p : roots) {
        std::error_code ec;
        if (fs::is_directory(p, ec)) {
            for (const auto& entry : fs::directory_iterator(p, ec)) {
                if (entry.is_regular_file(ec))
                    files.push_back(entry.path());
            }
        } else {
            files.push_back(p);
        }
    }
    if (exclude)
        std::erase_if(files, exclude);
    std::ranges::sort(files);
    files.erase(std::ranges::unique(files).begin(), files.end());
    return files;
}

std::vector<FileWatcher::Entry> FileWatcher::snapshot(
    const std::vector<fs::path>& files)
{
    std::vector<Entry> entries;
    entries.reserve(files.size());
    for (const auto& p : files) {
        Entry entry { .path = p };
        std::error_code ec;
        auto mtime = fs::last_write_time(p, ec);
        if (!ec) {
            entry.exists = true;
            entry.mtimeNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                mtime.time_since_epoch())
                                .count();
            entry.size = fs::file_size(p, ec);
            if (ec)
                entry.size = 0;
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

std::vector<fs::path> FileWatcher::diff(const std::vector<Entry>& before,
    const std::vector<Entry>& after)
{
    std::map<fs::path, const Entry*> byPath;
    for (const auto& entry : before)
        byPath[entry.path] = &entry;

    std::vector<fs::path> changed;
    for (const auto& entry : after) {
        auto it = byPath.find(entry.path);
        if (it == byPath.end()) {
            changed.push_back(entry.path); // newly watched / newly created
        } else {
            if (*it->second != entry)
                changed.push_back(entry.path);
            byPath.erase(it);
        }
    }
    for (const auto& [path, entry] : byPath)
        changed.push_back(path); // no longer present in `after`

    std::ranges::sort(changed);
    return changed;
}

void FileWatcher::wakeNativeLocked()
{
    if (m_wakeNative)
        m_wakeNative();
}

// The analyzer thinks onStop outlives this frame through stopToken, but
// std::stop_callback deregisters itself when destroyed.
// NOLINTBEGIN(clang-analyzer-core.StackAddressEscape)
bool FileWatcher::sleepFor(std::chrono::milliseconds duration,
    std::stop_token& stopToken)
{
    std::stop_callback onStop(stopToken, [this] {
        {
            std::lock_guard lock(m_mutex);
        }
        m_wake.notify_all();
    });
    std::unique_lock lock(m_mutex);
    bool woken = m_wake.wait_for(lock, duration,
        [&] { return m_nudged || stopToken.stop_requested(); });
    if (m_nudged) {
        m_nudged = false;
        return false;
    }
    return !stopToken.stop_requested() && !woken;
}
// NOLINTEND(clang-analyzer-core.StackAddressEscape)

void FileWatcher::nudge()
{
    {
        std::lock_guard lock(m_mutex);
        m_nudged = true;
        wakeNativeLocked();
    }
    m_wake.notify_all();
}

std::vector<fs::path> FileWatcher::waitForChange(std::stop_token stopToken,
    const std::optional<std::vector<Entry>>& since)
{
    auto watched = expandedWatchSet();
    auto baseline = snapshot(watched);
    if (since) {
        // Keep the pre-build state of every path that existed in `since`;
        // paths only the build revealed keep their current state.
        std::map<fs::path, const Entry*> earlier;
        for (const auto& entry : *since)
            earlier[entry.path] = &entry;
        for (auto& entry : baseline)
            if (auto it = earlier.find(entry.path); it != earlier.end())
                entry = *it->second;
    }

    auto consumeNudgeOrStop = [&] {
        std::lock_guard lock(m_mutex);
        if (m_nudged) {
            m_nudged = false;
            return true;
        }
        return stopToken.stop_requested();
    };

    // The changed paths; empty when the files ended up as they were (an edit
    // undone at once), nullopt when a stop or nudge cut the wait short.
    auto settle = [&](std::vector<Entry> current) -> std::optional<std::vector<fs::path>> {
        // Quiet period: wait until two consecutive snapshots agree, so a burst
        // of editor writes (write temp + rename) triggers one rebuild.
        while (true) {
            if (!sleepFor(m_quietPeriod, stopToken))
                return std::nullopt;
            auto settled = snapshot(expandedWatchSet());
            if (settled == current)
                break;
            current = std::move(settled);
        }
        return diff(baseline, current);
    };

    // Fast check: a save that landed while the build ran is already visible.
    {
        auto current = snapshot(watched);
        if (!diff(baseline, current).empty()) {
            auto changed = settle(std::move(current));
            if (!changed || !changed->empty())
                return std::move(changed).value_or(std::vector<fs::path> { });
        }
    }

    std::vector<fs::path> roots;
    {
        std::lock_guard lock(m_mutex);
        roots = m_watchSet;
    }
    NativeWaiter native(roots, watched);
    // Lets nudge() and the stop token wake the waiter; unregistered before
    // `native` is destroyed.
    struct WakeRegistration {
        FileWatcher* self;
        WakeRegistration(FileWatcher* s, NativeWaiter& waiter)
            : self(s)
        {
            std::lock_guard lock(self->m_mutex);
            self->m_wakeNative = [&waiter] { waiter.wake(); };
        }
        WakeRegistration(const WakeRegistration&) = delete;
        WakeRegistration& operator=(const WakeRegistration&) = delete;
        ~WakeRegistration()
        {
            std::lock_guard lock(self->m_mutex);
            self->m_wakeNative = nullptr;
        }
    };
    std::optional<WakeRegistration> reg;
    std::optional<std::stop_callback<std::function<void()>>> stopWake;
    if (native.ready()) {
        reg.emplace(this, native);
        stopWake.emplace(stopToken, std::function<void()>([this] {
            std::lock_guard lock(m_mutex);
            wakeNativeLocked();
        }));
    }

    while (true) {
        if (consumeNudgeOrStop())
            return { };

        if (native.ready()) {
            native.wait(m_pollInterval);
            if (consumeNudgeOrStop())
                return { };
        } else if (!sleepFor(m_pollInterval, stopToken)) {
            return { };
        }

        watched = expandedWatchSet();
        auto current = snapshot(watched);
        if (diff(baseline, current).empty())
            continue;

        auto changed = settle(std::move(current));
        if (!changed || !changed->empty())
            return std::move(changed).value_or(std::vector<fs::path> { });
    }
}

} // namespace maketex::cli
