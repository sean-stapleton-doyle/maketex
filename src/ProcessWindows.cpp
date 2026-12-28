// Windows implementation of maketex::Process.
//
// CreateProcessW with stdout/stderr on pipes and stdin on NUL; only those
// three handles are inherited. The child runs in a Job Object, so kill(), a
// timeout or a stop request ends the whole process tree (a shell-escape
// child included), and nothing outlives maketex: the job is killed when its
// last handle closes. Two threads drain the pipes while wait() watches the
// limits, the counterpart of poll() on POSIX.

#include "maketex/Process.h"

#include "maketex/BoundedOutput.h"

#include "maketex/build/TexSystemRoots.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cwchar>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace maketex {

namespace {

    // A HANDLE closed on scope exit. Win32 uses both nullptr and
    // INVALID_HANDLE_VALUE for "none".
    class Handle {
    public:
        Handle() = default;
        explicit Handle(HANDLE h)
            : m_h(h)
        {
        }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
        Handle(Handle&& other) noexcept
            : m_h(std::exchange(other.m_h, nullptr))
        {
        }
        Handle& operator=(Handle&& other) noexcept
        {
            if (this != &other) {
                reset();
                m_h = std::exchange(other.m_h, nullptr);
            }
            return *this;
        }
        ~Handle() { reset(); }

        HANDLE get() const { return m_h; }
        explicit operator bool() const { return m_h != nullptr && m_h != INVALID_HANDLE_VALUE; }
        void reset() noexcept
        {
            if (*this)
                ::CloseHandle(m_h);
            m_h = nullptr;
        }

    private:
        HANDLE m_h = nullptr;
    };

    [[noreturn]] void throwLastError(const std::string& what)
    {
        DWORD err = ::GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
            // What launchProcess (and posix_spawnp's callers) recognise as
            // "not installed".
            throw std::system_error(ENOENT, std::generic_category(), what);
        throw std::system_error(static_cast<int>(err), std::system_category(), what);
    }

    // maketex's strings are UTF-8 (the build uses /utf-8); Windows wants UTF-16.
    std::wstring widen(std::string_view s)
    {
        if (s.empty())
            return { };
        int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring out(static_cast<size_t>(n), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }

    bool equalsIgnoringCase(std::wstring_view a, std::wstring_view b)
    {
        return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                   static_cast<int>(b.size()), TRUE)
            == CSTR_EQUAL;
    }

    // An environment entry's name; "=C:=C:\dir" (a drive's working
    // directory) is named "=C:".
    std::wstring_view envName(std::wstring_view entry)
    {
        auto eq = entry.find(L'=', 1);
        return entry.substr(0, eq);
    }

    // The program argv[0] names, found the way posix_spawnp would: a path
    // as given, a bare name through PATH (and PATHEXT: "pdflatex" finds
    // pdflatex.exe). Never CreateProcess's own search, which tries the
    // current directory first.
    fs::path resolveProgram(const std::string& program)
    {
        std::error_code ec;
        fs::path p = fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(program.data()), program.size()));
        if (p.has_parent_path()) {
            if (fs::is_regular_file(p, ec))
                return p;
            if (!p.has_extension()) {
                fs::path exe = p;
                exe += ".exe";
                if (fs::is_regular_file(exe, ec))
                    return exe;
            }
        } else if (auto found = build::findOnPath(program)) {
            return *found;
        }
        throw std::system_error(ENOENT, std::generic_category(), "CreateProcess: " + program);
    }

    // Quotes one argument for the command line so that the child's C
    // runtime (CommandLineToArgvW rules) splits it back into exactly arg.
    void appendArgument(std::wstring& cmd, std::wstring_view arg)
    {
        if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
            cmd += arg;
            return;
        }
        cmd += L'"';
        size_t backslashes = 0;
        for (wchar_t c : arg) {
            if (c == L'\\') {
                ++backslashes;
                continue;
            }
            // Backslashes are literal unless they precede a quote.
            cmd.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
            backslashes = 0;
            cmd += c;
        }
        cmd.append(backslashes * 2, L'\\'); // before the closing quote
        cmd += L'"';
    }

    bool isBatchFile(const fs::path& p)
    {
        auto ext = p.extension().wstring();
        return equalsIgnoringCase(ext, L".bat") || equalsIgnoringCase(ext, L".cmd");
    }

    // The application and command line CreateProcessW runs. A batch file
    // (TeX Live's tlmgr.bat) runs under cmd.exe, which re-parses the line
    // with its own rules: every argument is quoted, so & | < > ^ ( ) stay
    // literal, and arguments cmd cannot quote safely (% expands even
    // inside quotes) are refused rather than risk running something else.
    std::pair<std::wstring, std::wstring> commandLine(const fs::path& program,
        std::span<const std::string> argv)
    {
        if (!isBatchFile(program)) {
            std::wstring cmd = L"\"" + program.wstring() + L"\"";
            for (const auto& a : argv.subspan(1)) {
                cmd += L' ';
                appendArgument(cmd, widen(a));
            }
            return { program.wstring(), std::move(cmd) };
        }
        std::wstring cmd = L"cmd.exe /d /v:off /s /c \"\"" + program.wstring() + L"\"";
        for (const auto& a : argv.subspan(1)) {
            if (a.find_first_of("%\"\r\n") != std::string::npos)
                throw std::invalid_argument("Process: cannot pass \"" + a + "\" to batch file "
                    + program.string() + " (cmd.exe has no safe quoting for % \" or newlines)");
            cmd += L" \"" + widen(a) + L"\"";
        }
        cmd += L'"';
        std::array<wchar_t, MAX_PATH> system { };
        ::GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
        return { std::wstring(system.data()) + L"\\cmd.exe", std::move(cmd) };
    }

    // The inherited environment (unless inherit is false) with extraEnv
    // overriding variables of the same name (case-insensitively, as Windows
    // compares them), as the sorted, double-NUL-terminated block
    // CreateProcessW takes.
    std::vector<wchar_t> environmentBlock(
        std::span<const std::pair<std::string, std::string>> extraEnv, bool inherit)
    {
        std::vector<std::wstring> overrides;
        for (const auto& [key, value] : extraEnv)
            overrides.push_back(widen(key) + L"=" + widen(value));

        std::vector<std::wstring> entries;
        if (wchar_t* inherited = inherit ? ::GetEnvironmentStringsW() : nullptr) {
            for (const wchar_t* e = inherited; *e; e += std::wcslen(e) + 1) {
                std::wstring_view entry(e);
                bool replaced = std::ranges::any_of(overrides,
                    [&](const std::wstring& o) { return equalsIgnoringCase(envName(o), envName(entry)); });
                if (!replaced)
                    entries.emplace_back(entry);
            }
            ::FreeEnvironmentStringsW(inherited);
        }
        entries.insert(entries.end(), overrides.begin(), overrides.end());
        std::ranges::stable_sort(entries, [](const std::wstring& a, const std::wstring& b) {
            auto na = envName(a);
            auto nb = envName(b);
            return ::CompareStringOrdinal(na.data(), static_cast<int>(na.size()), nb.data(),
                       static_cast<int>(nb.size()), TRUE)
                == CSTR_LESS_THAN;
        });

        std::vector<wchar_t> block;
        for (const auto& e : entries) {
            block.insert(block.end(), e.begin(), e.end());
            block.push_back(L'\0');
        }
        block.push_back(L'\0');
        if (entries.empty())
            block.push_back(L'\0'); // an empty block is still two NULs
        return block;
    }

    // An inheritable pipe whose read end stays with this process.
    std::pair<Handle, Handle> outputPipe(const char* name)
    {
        SECURITY_ATTRIBUTES sa { .nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE };
        HANDLE read = nullptr;
        HANDLE write = nullptr;
        if (!::CreatePipe(&read, &write, &sa, 0))
            throwLastError(std::string("CreatePipe(") + name + ")");
        Handle r(read);
        Handle w(write);
        if (!::SetHandleInformation(r.get(), HANDLE_FLAG_INHERIT, 0))
            throwLastError("SetHandleInformation");
        return { std::move(r), std::move(w) };
    }

} // namespace

struct Process::Impl {
    Handle job;
    Handle process;
    Handle stdoutRead;
    Handle stderrRead;
    std::atomic<bool> killed { false };

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    ~Impl()
    {
        // Never collected by wait(): end the tree. Closing the job would
        // too (KILL_ON_JOB_CLOSE); this also waits for it to be gone.
        if (process) {
            ::TerminateJobObject(job.get(), 1);
            ::WaitForSingleObject(process.get(), 5000);
        }
    }

    void terminate() noexcept
    {
        killed = true;
        ::TerminateJobObject(job.get(), 1);
    }
};

Process::Process(std::span<const std::string> argv,
    const std::filesystem::path& workingDir,
    std::span<const std::pair<std::string, std::string>> extraEnv,
    bool inheritEnvironment)
{
    if (argv.empty())
        throw std::invalid_argument("Process: argv must not be empty");
    m_impl = std::make_unique<Impl>();
    auto& self = *m_impl;

    const fs::path program = resolveProgram(argv.front());
    auto [application, cmd] = commandLine(program, argv);

    auto [outRead, outWrite] = outputPipe("stdout");
    auto [errRead, errWrite] = outputPipe("stderr");
    SECURITY_ATTRIBUTES inheritable { .nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr, .bInheritHandle = TRUE };
    Handle nul(::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inheritable,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!nul)
        throwLastError("opening NUL");

    // Inherit exactly these three handles, never another inheritable one
    // this process happens to hold.
    std::array<HANDLE, 3> inherited { nul.get(), outWrite.get(), errWrite.get() };
    SIZE_T attrSize = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
    std::vector<std::byte> attrStorage(attrSize);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
    if (!::InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize))
        throwLastError("InitializeProcThreadAttributeList");
    struct AttrListGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttrListGuard() { ::DeleteProcThreadAttributeList(list); }
    } attrGuard { attrs };
    if (!::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
            sizeof(inherited), nullptr, nullptr))
        throwLastError("UpdateProcThreadAttribute");

    STARTUPINFOEXW si { };
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nul.get();
    si.StartupInfo.hStdOutput = outWrite.get();
    si.StartupInfo.hStdError = errWrite.get();
    si.lpAttributeList = attrs;

    std::vector<wchar_t> env;
    if (!extraEnv.empty() || !inheritEnvironment)
        env = environmentBlock(extraEnv, inheritEnvironment);
    std::wstring dir = workingDir.empty() ? std::wstring { } : workingDir.wstring();

    self.job = Handle(::CreateJobObjectW(nullptr, nullptr));
    if (!self.job)
        throwLastError("CreateJobObject");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits { };
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!::SetInformationJobObject(self.job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        throwLastError("SetInformationJobObject");

    PROCESS_INFORMATION pi { };
    // Suspended until it is in the job, so not even its first child escapes.
    if (!::CreateProcessW(application.c_str(), cmd.data(), nullptr, nullptr, TRUE,
            EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
            env.empty() ? nullptr : env.data(), dir.empty() ? nullptr : dir.c_str(),
            &si.StartupInfo, &pi))
        throwLastError("CreateProcess: " + argv.front());
    self.process = Handle(pi.hProcess);
    Handle thread(pi.hThread);
    if (!::AssignProcessToJobObject(self.job.get(), self.process.get())) {
        ::TerminateProcess(self.process.get(), 1);
        throwLastError("AssignProcessToJobObject");
    }
    ::ResumeThread(thread.get());

    // The write ends and NUL close here: the child holds its own copies,
    // and the pipes reach EOF only once no writer is left.
    self.stdoutRead = std::move(outRead);
    self.stderrRead = std::move(errRead);
}

Process::Process(Process&&) noexcept = default;
Process& Process::operator=(Process&&) noexcept = default;
Process::~Process() = default;

int Process::id() const noexcept
{
    return m_impl && m_impl->process ? static_cast<int>(GetProcessId(m_impl->process.get())) : -1;
}

void Process::kill() noexcept
{
    if (m_impl && m_impl->process)
        m_impl->terminate();
}

void Process::endAll() noexcept
{
    // Every child runs in a job object that ends with its last handle, and
    // this process holds the only one: exiting kills them all.
}

ProcessResult Process::wait(const WaitLimits& limits)
{
    using Clock = std::chrono::steady_clock;
    ProcessResult result;
    auto& self = *m_impl;

    std::mutex mutex;
    std::condition_variable drained;
    int open = 2;
    BoundedOutput stdoutKept(limits.maxOutputBytes);
    BoundedOutput stderrKept(limits.maxOutputBytes);
    auto drain = [&](HANDLE pipe, BoundedOutput& out) {
        std::array<char, 65536> buf;
        DWORD n = 0;
        // Fails with ERROR_BROKEN_PIPE once every writer has closed.
        while (::ReadFile(pipe, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) && n > 0)
            out.append({ buf.data(), n });
        std::lock_guard lock(mutex);
        --open;
        drained.notify_all();
    };

    std::optional<Clock::time_point> deadline;
    if (limits.timeout)
        deadline = Clock::now() + *limits.timeout;
    const bool limited = deadline || limits.stop.stop_possible();
    constexpr auto kSlice = std::chrono::milliseconds(100);

    auto limitReached = [&] {
        if (limits.stop.stop_requested())
            result.cancelled = true;
        else if (deadline && Clock::now() >= *deadline)
            result.timedOut = true;
        return result.cancelled || result.timedOut;
    };

    {
        std::jthread outReader(drain, self.stdoutRead.get(), std::ref(stdoutKept));
        std::jthread errReader(drain, self.stderrRead.get(), std::ref(stderrKept));
        // Declared after the readers, so it runs before they are joined:
        // whatever ends this scope, a killed tree lets the pipes reach EOF.
        struct EndTreeOnUnwind {
            Impl& self;
            bool armed = true;
            ~EndTreeOnUnwind()
            {
                if (armed)
                    self.terminate();
            }
        } unwind { self };

        std::unique_lock lock(mutex);
        while (open > 0) {
            if (!limited) {
                drained.wait(lock, [&] { return open == 0; });
                break;
            }
            if (drained.wait_for(lock, kSlice, [&] { return open == 0; }))
                break;
            if (limitReached())
                break;
        }
        unwind.armed = result.cancelled || result.timedOut;
        lock.unlock();
    }
    self.stdoutRead.reset();
    self.stderrRead.reset();
    // The readers have been joined: the buffers are ours alone.
    result.outputTruncated = stdoutKept.truncated() || stderrKept.truncated();
    result.stdoutOutput = stdoutKept.take();
    result.stderrOutput = stderrKept.take();

    // A program can close its output and run on: the limits still hold.
    const DWORD slice = limited ? static_cast<DWORD>(kSlice.count()) : INFINITE;
    while (::WaitForSingleObject(self.process.get(), slice) == WAIT_TIMEOUT) {
        if (!self.killed && limitReached())
            self.terminate();
    }
    DWORD code = 0;
    ::GetExitCodeProcess(self.process.get(), &code);
    self.process.reset();

    result.exitCode = (result.cancelled || result.timedOut || self.killed) ? -1 : static_cast<int>(code);
    return result;
}

} // namespace maketex
