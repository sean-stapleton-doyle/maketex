#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <vector>

namespace maketex::cli {

struct FileWatcherEntry {
    std::filesystem::path path;
    std::int64_t mtimeNs = 0;
    std::uintmax_t size = 0;
    bool exists = false;

    bool operator==(const FileWatcherEntry&) const = default;
};

// Minimal abstract interface for file watching so watch-loop orchestration can
// be driven deterministically by scripted fakes in unit tests.
class IFileWatcher {
public:
    using Entry = FileWatcherEntry;
    // Paths for which this returns true are never watched — applied after
    // directories are expanded, so a watched directory cannot smuggle in
    // the build's own outputs.
    using Exclusion = std::function<bool(const std::filesystem::path&)>;

    virtual ~IFileWatcher() = default;

    // Replaces the watched paths. Directories contribute their regular files
    // (non-recursive) at poll time, so newly created files are seen.
    virtual void setWatchSet(std::vector<std::filesystem::path> paths,
        Exclusion exclude = { }) = 0;

    // The current state of the watch set, to pass to waitForChange later.
    virtual std::vector<Entry> captureBaseline() const = 0;

    // Blocks until at least one watched file changes, then keeps polling
    // until a quiet period passes so editor save sequences coalesce; returns
    // the changed paths. Returns empty when stopToken was triggered or
    // nudge() was called — callers distinguish via stopToken.
    //
    // Changes are measured against `since` when given — a baseline captured
    // before a build, so a save made while it ran still counts. Paths not in
    // `since` (discovered by that build) start from their current state.
    virtual std::vector<std::filesystem::path> waitForChange(std::stop_token stopToken,
        const std::optional<std::vector<Entry>>& since = std::nullopt) = 0;

    // Wakes a pending waitForChange immediately (forced rebuild).
    virtual void nudge() = 0;
};

// Watches a fixed set of files for mtime/size/existence changes. Native OS
// file events (through efsw: FSEvents on macOS, inotify on Linux,
// ReadDirectoryChangesW on Windows) wake it as soon as a file is saved; a
// periodic stat fallback keeps it reliable on network filesystems, large
// watch sets, and anywhere events do not arrive.
class FileWatcher : public IFileWatcher {
public:
    using Entry = FileWatcherEntry;
    using Exclusion = IFileWatcher::Exclusion;

    explicit FileWatcher(std::chrono::milliseconds pollInterval,
        std::chrono::milliseconds quietPeriod = std::chrono::milliseconds(80));

    void setWatchSet(std::vector<std::filesystem::path> paths,
        Exclusion exclude = { }) override;

    std::vector<Entry> captureBaseline() const override;

    std::vector<std::filesystem::path> waitForChange(std::stop_token stopToken,
        const std::optional<std::vector<Entry>>& since = std::nullopt) override;

    void nudge() override;

    static std::vector<Entry> snapshot(
        const std::vector<std::filesystem::path>& files);

    // Paths whose entries differ between the two snapshots, including files
    // that appear in only one of them.
    static std::vector<std::filesystem::path> diff(
        const std::vector<Entry>& before, const std::vector<Entry>& after);

private:
    // The current watch set with directories expanded to their files.
    std::vector<std::filesystem::path> expandedWatchSet() const;

    // Sleeps for duration; returns false when woken by stop or nudge.
    bool sleepFor(std::chrono::milliseconds duration, std::stop_token& stopToken);

    // Signals an active native event waiter (if any) to wake immediately.
    void wakeNativeLocked();

    std::chrono::milliseconds m_pollInterval;
    std::chrono::milliseconds m_quietPeriod;
    std::vector<std::filesystem::path> m_watchSet;
    Exclusion m_exclude;

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    bool m_nudged = false;
    // Wakes the native waiter of the waitForChange in progress, if any.
    std::function<void()> m_wakeNative;
};

} // namespace maketex::cli
