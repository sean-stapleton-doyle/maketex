#include "CliRunner.h"

#include "maketex/PathList.h"
#include "maketex/Process.h"
#include "maketex/build/TexSystemRoots.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <thread>
#else
#include <unistd.h>

#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#if __has_include(<util.h>)
#include <util.h> // forkpty on macOS
#else
#include <pty.h> // forkpty on Linux
#endif

extern char** environ;
#endif

namespace fs = std::filesystem;

namespace maketex::e2e {

namespace {

    std::optional<fs::path> onPath(const std::string& name)
    {
        return build::findOnPath(name);
    }

    // Single quotes for the shell, with embedded quotes escaped.
    std::string shellQuote(const std::string& s)
    {
        std::string out = "'";
        for (char c : s)
            out += c == '\'' ? std::string("'\\''") : std::string(1, c);
        return out + "'";
    }

    // The parent's environment with `overrides` on top.
    std::map<std::string, std::string> mergedEnvironment(const std::map<std::string, std::string>& overrides)
    {
        std::map<std::string, std::string> merged;
#ifdef _WIN32
        // Windows names are case-insensitive: key by the upper-case name so
        // an override replaces the inherited spelling (Path vs PATH).
        std::map<std::string, std::string> spelled;
        auto upper = [](std::string k) {
            for (auto& c : k)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return k;
        };
        wchar_t* block = GetEnvironmentStringsW();
        for (const wchar_t* e = block; *e; e += wcslen(e) + 1) {
            int n = WideCharToMultiByte(CP_UTF8, 0, e, -1, nullptr, 0, nullptr, nullptr);
            std::string entry(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
            WideCharToMultiByte(CP_UTF8, 0, e, -1, entry.data(), n, nullptr, nullptr);
            auto eq = entry.find('=', 1); // "=C:=C:\\dir" entries start with '='
            if (eq == std::string::npos)
                continue;
            auto key = entry.substr(0, eq);
            spelled[upper(key)] = key;
            merged[upper(key)] = entry.substr(eq + 1);
        }
        FreeEnvironmentStringsW(block);
        for (const auto& [k, v] : overrides) {
            spelled.try_emplace(upper(k), k);
            merged[upper(k)] = v;
        }
        std::map<std::string, std::string> result;
        for (const auto& [k, v] : merged)
            result[spelled[k]] = v;
        return result;
#else
        for (char** e = environ; *e; ++e) {
            std::string_view entry(*e);
            auto eq = entry.find('=');
            merged[std::string(entry.substr(0, eq))] = std::string(entry.substr(eq + 1));
        }
        for (const auto& [k, v] : overrides)
            merged[k] = v;
        return merged;
#endif
    }

#ifdef _WIN32
    std::wstring widen(std::string_view s)
    {
        if (s.empty())
            return { };
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
        return w;
    }

    // One argument quoted for CommandLineToArgvW (and the C runtime).
    void appendArgument(std::wstring& line, const std::wstring& arg)
    {
        if (!line.empty())
            line += L' ';
        if (!arg.empty() && arg.find_first_of(L" \t\"") == std::wstring::npos) {
            line += arg;
            return;
        }
        line += L'"';
        std::size_t backslashes = 0;
        for (wchar_t c : arg) {
            if (c == L'\\') {
                ++backslashes;
                continue;
            }
            line.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
            backslashes = 0;
            line += c;
        }
        line.append(backslashes * 2, L'\\');
        line += L'"';
    }

    // Removes the terminal control sequences ConPTY writes around the text
    // (cursor moves, colours, window titles), leaving what the user reads.
    std::string stripTerminalControls(const std::string& in)
    {
        std::string out;
        for (std::size_t i = 0; i < in.size(); ++i) {
            char c = in[i];
            if (c != '\x1b') {
                if (c != '\r')
                    out += c;
                continue;
            }
            if (i + 1 >= in.size())
                break;
            char kind = in[++i];
            if (kind == '[') { // CSI: parameters, then a final byte @ to ~
                while (i + 1 < in.size() && !(in[i + 1] >= '@' && in[i + 1] <= '~'))
                    ++i;
                ++i;
            } else if (kind == ']') { // OSC: up to BEL or ESC backslash
                while (i + 1 < in.size() && in[i + 1] != '\a' && in[i + 1] != '\x1b')
                    ++i;
                ++i;
                if (i < in.size() && in[i] == '\x1b')
                    ++i;
            } // any other escape is two bytes, both dropped
        }
        return out;
    }
#endif

#ifdef _WIN32
    // The POSIX shell that runs FakeToolchain stubs on Windows: the sh.exe
    // of Git for Windows, which every build machine has for CPM.
    fs::path stubShell()
    {
        if (const char* explicitShell = std::getenv("MAKETEX_TEST_SH"); explicitShell && *explicitShell)
            return explicitShell;
        if (auto git = build::findOnPath("git")) {
            // <Git>\cmd\git.exe or <Git>\mingw64\bin\git.exe
            for (auto dir = git->parent_path(); dir.has_relative_path(); dir = dir.parent_path()) {
                if (auto sh = dir / "bin" / "sh.exe"; fs::is_regular_file(sh))
                    return sh;
            }
        }
        if (auto sh = build::findOnPath("sh"))
            return *sh;
        throw std::runtime_error("FakeToolchain needs a POSIX sh on Windows: install Git for Windows "
                                 "or set MAKETEX_TEST_SH");
    }
#endif

} // namespace

CliRunner::CliRunner(fs::path sandbox)
{
    fs::create_directories(sandbox / "home");
    fs::create_directories(sandbox / "cache");
    m_env["HOME"] = (sandbox / "home").string();
    m_env["XDG_CACHE_HOME"] = (sandbox / "cache").string();
#ifdef _WIN32
    // maketex finds the home directory through USERPROFILE when HOME is unset.
    m_env["USERPROFILE"] = (sandbox / "home").string();
#endif
    // Deterministic, plain output whatever the developer's terminal says.
    m_env["NO_COLOR"] = "1";
}

void CliRunner::prependPath(const fs::path& dir)
{
    std::string current;
    if (m_env.contains("PATH"))
        current = m_env["PATH"];
    else if (const char* inherited = std::getenv("PATH"))
        current = inherited;
    m_env["PATH"] = dir.string() + kPathListSeparator + current;
}

std::vector<std::pair<std::string, std::string>> CliRunner::environment() const
{
    return { m_env.begin(), m_env.end() };
}

fs::path CliRunner::binary()
{
    return MAKETEX_BINARY;
}

CliResult CliRunner::run(const std::vector<std::string>& args, const fs::path& cwd,
    std::chrono::seconds timeout) const
{
    std::vector<std::string> argv { binary().string() };
    argv.insert(argv.end(), args.begin(), args.end());
    auto env = environment();
    auto r = Process(argv, cwd, env).wait({ .timeout = timeout });
    return CliResult {
        .exitCode = r.exitCode,
        .out = std::move(r.stdoutOutput),
        .err = std::move(r.stderrOutput),
        .timedOut = r.timedOut,
    };
}

#ifdef _WIN32
CliResult CliRunner::runInTerminal(const std::vector<std::string>& args, const fs::path& cwd,
    const std::string& input, std::chrono::seconds timeout) const
{
    // A Windows pseudo console (ConPTY): the child's console is real, so it
    // sees a terminal exactly as it would in Windows Terminal.
    HANDLE inRead = nullptr, inWrite = nullptr, outRead = nullptr, outWrite = nullptr;
    if (!CreatePipe(&inRead, &inWrite, nullptr, 0) || !CreatePipe(&outRead, &outWrite, nullptr, 0))
        throw std::runtime_error("CreatePipe failed");
    // Wide enough that no line wraps: wrapping would split the text tests look for.
    HPCON console = nullptr;
    if (FAILED(CreatePseudoConsole(COORD { 512, 64 }, inRead, outWrite, 0, &console)))
        throw std::runtime_error("CreatePseudoConsole failed");
    CloseHandle(inRead); // the pseudo console holds its own copies
    CloseHandle(outWrite);

    // Read everything the console renders; ClosePseudoConsole below blocks
    // until this output is drained.
    std::string raw;
    std::thread reader([&] {
        std::array<char, 4096> buf;
        DWORD n = 0;
        while (ReadFile(outRead, buf.data(), static_cast<DWORD>(buf.size()), &n, nullptr) && n > 0)
            raw.append(buf.data(), n);
    });

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<char> attrStorage(size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrStorage.data());
    InitializeProcThreadAttributeList(attrs, 1, 0, &size);
    UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, console, sizeof(console),
        nullptr, nullptr);
    STARTUPINFOEXW si { };
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = attrs;

    std::wstring commandLine;
    appendArgument(commandLine, binary().wstring());
    for (const auto& a : args)
        appendArgument(commandLine, widen(a));

    auto merged = mergedEnvironment(m_env);
    merged.erase("NO_COLOR"); // a terminal user's view
    std::wstring envBlock;
    for (const auto& [k, v] : merged) {
        envBlock += widen(k + "=" + v);
        envBlock += L'\0';
    }
    envBlock += L'\0';

    PROCESS_INFORMATION pi { };
    auto dir = cwd.wstring();
    BOOL started = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, envBlock.data(), dir.c_str(),
        &si.StartupInfo, &pi);
    DeleteProcThreadAttributeList(attrs);
    if (!started) {
        ClosePseudoConsole(console);
        CloseHandle(inWrite);
        reader.join();
        CloseHandle(outRead);
        throw std::runtime_error("cannot start " + binary().string() + " in a pseudo console");
    }
    CloseHandle(pi.hThread);

    // Enter is a carriage return to a console.
    std::string typed = input;
    for (auto& c : typed)
        if (c == '\n')
            c = '\r';
    if (!typed.empty()) {
        DWORD written = 0;
        WriteFile(inWrite, typed.data(), static_cast<DWORD>(typed.size()), &written, nullptr);
    }

    CliResult result;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(timeout).count();
    if (WaitForSingleObject(pi.hProcess, static_cast<DWORD>(ms)) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, INFINITE);
        result.timedOut = true;
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    result.exitCode = result.timedOut ? -1 : static_cast<int>(code);
    CloseHandle(pi.hProcess);

    ClosePseudoConsole(console); // flushes, then ends the output pipe
    reader.join();
    CloseHandle(outRead);
    CloseHandle(inWrite);
    result.out = stripTerminalControls(raw);
    return result;
}

#else
CliResult CliRunner::runInTerminal(const std::vector<std::string>& args, const fs::path& cwd,
    const std::string& input, std::chrono::seconds timeout) const
{
    // Everything the child needs is prepared before fork: after it, only
    // async-signal-safe calls (chdir, execve) may run in this threaded
    // process.
    std::vector<std::string> argvStorage { binary().string() };
    argvStorage.insert(argvStorage.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argvStorage)
        argv.push_back(a.data());
    argv.push_back(nullptr);

    auto merged = mergedEnvironment(m_env);
    merged.erase("NO_COLOR"); // a terminal user's view
    std::vector<std::string> envStorage;
    for (const auto& [k, v] : merged)
        envStorage.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (auto& e : envStorage)
        envp.push_back(e.data());
    envp.push_back(nullptr);
    std::string dir = cwd.string();

    int master = -1;
    pid_t pid = ::forkpty(&master, nullptr, nullptr, nullptr);
    if (pid < 0)
        throw std::runtime_error("forkpty failed");
    if (pid == 0) {
        if (::chdir(dir.c_str()) != 0)
            ::_exit(126);
        ::execve(argv[0], argv.data(), envp.data());
        ::_exit(127);
    }

    if (!input.empty())
        (void)::write(master, input.data(), input.size());

    CliResult result;
    auto deadline = std::chrono::steady_clock::now() + timeout;
    std::array<char, 4096> buf;
    while (true) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) {
            ::kill(pid, SIGKILL);
            result.timedOut = true;
            break;
        }
        pollfd pfd { master, POLLIN, 0 };
        if (::poll(&pfd, 1, static_cast<int>(left.count())) <= 0)
            continue;
        auto n = ::read(master, buf.data(), buf.size());
        if (n <= 0)
            break; // EIO once the child has exited and closed the terminal
        result.out.append(buf.data(), static_cast<size_t>(n));
    }
    ::close(master);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    result.exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    // Terminals turn \n into \r\n.
    std::erase(result.out, '\r');
    return result;
}
#endif

FakeToolchain::FakeToolchain(fs::path dir)
    : m_dir(std::move(dir))
    , m_log(m_dir / "calls.log")
{
    fs::create_directories(m_dir);
    std::ofstream(m_log).flush();
}

void FakeToolchain::add(const std::string& name, const std::string& body)
{
    std::string script = "#!/bin/sh\n"
                         "echo \""
        + name + " $*\" >> " + shellQuote(m_log.string()) + "\n" + body + "\n";
#ifdef _WIN32
    // The shell script, plus a name.bat that Windows finds on PATH and runs
    // it with Git's sh. MSYS must pass arguments that look like paths
    // ("/foo.sty$") through untouched.
    auto sh = m_dir / (name + ".sh");
    std::ofstream(sh, std::ios::binary) << "#!/bin/sh\nexport MSYS_NO_PATHCONV=1\n"
                                        << script.substr(script.find('\n') + 1);
    std::ofstream(m_dir / (name + ".bat"), std::ios::binary)
        << "@\"" << stubShell().string() << "\" \"" << sh.string() << "\" %*\r\n";
#else
    auto path = m_dir / name;
    std::ofstream(path) << script;
    fs::permissions(path, fs::perms::owner_all);
#endif
}

void FakeToolchain::wrap(const std::string& name,
    const std::vector<std::pair<std::string, std::string>>& cases)
{
    auto real = onPath(name);
    if (!real)
        throw std::runtime_error("cannot wrap " + name + ": not on PATH");
    std::string body = "case \"$*\" in\n";
    for (const auto& [pattern, answer] : cases)
        body += "  " + pattern + ") " + answer + " ;;\n";
    body += "  *) exec " + shellQuote(real->string()) + " \"$@\" ;;\nesac";
    add(name, body);
}

std::vector<std::string> FakeToolchain::calls() const
{
    std::vector<std::string> lines;
    std::ifstream in(m_log);
    std::string line;
    while (std::getline(in, line))
        lines.push_back(line);
    return lines;
}

bool contains(const std::string& text, const std::string& needle)
{
    return text.find(needle) != std::string::npos;
}

} // namespace maketex::e2e
