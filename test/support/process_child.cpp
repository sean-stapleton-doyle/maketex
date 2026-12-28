// A child process for the Process tests that behaves the same on every
// platform, so they need no /bin/sh, echo or dd (and so run on Windows).
//
//   process_child exit N          exit with status N
//   process_child out TEXT        TEXT and a newline on stdout
//   process_child err TEXT        TEXT and a newline on stderr
//   process_child both OUT ERR    OUT on stdout, ERR on stderr
//   process_child env NAME        the variable's value, or <unset>
//   process_child bytes N         N zero bytes on stdout
//   process_child stdin           copies stdin to stdout until EOF
//   process_child sleep MS        sleeps, then exits 0
//   process_child quiet MS        closes stdout and stderr, then sleeps
//   process_child args A...       each argument as [A] on its own line
//   process_child cwd             the working directory
//   process_child pid             its own process id
//   process_child write F TEXT [MS]  after MS milliseconds, F holds exactly TEXT
//   process_child copy SRC DST    copies SRC to DST; exit 1 if SRC is missing
//   process_child touch F         creates F (empty)
//   process_child barrier MINE PEER OUT
//                                 creates MINE, waits up to 4s for PEER to
//                                 exist, then writes "ok" to OUT; exit 1 on
//                                 timeout (proves two children overlap)

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <process.h> // _getpid
#else
#include <unistd.h> // getpid
#endif

int main(int argc, char* argv[])
{
#ifdef _WIN32
    // Bytes through unchanged: no \n -> \r\n on output.
    ::_setmode(::_fileno(stdout), _O_BINARY);
    ::_setmode(::_fileno(stderr), _O_BINARY);
    ::_setmode(::_fileno(stdin), _O_BINARY);
#endif
    if (argc < 2)
        return 64;
    std::string_view cmd = argv[1];
    auto arg = [&](int i) { return i < argc ? std::string(argv[i]) : std::string(); };

    if (cmd == "exit")
        return std::atoi(argv[2]);
    if (cmd == "pid") {
#ifdef _WIN32
        std::cout << ::_getpid() << "\n";
#else
        std::cout << ::getpid() << "\n";
#endif
    } else if (cmd == "out") {
        std::cout << arg(2) << "\n";
    } else if (cmd == "err") {
        std::cerr << arg(2) << "\n";
    } else if (cmd == "both") {
        std::cout << arg(2) << "\n"
                  << std::flush;
        std::cerr << arg(3) << "\n";
    } else if (cmd == "env") {
        const char* v = std::getenv(argv[2]);
        std::cout << (v ? v : "<unset>") << "\n";
    } else if (cmd == "bytes") {
        std::string zeros(static_cast<size_t>(std::atol(argv[2])), '\0');
        std::cout.write(zeros.data(), static_cast<std::streamsize>(zeros.size()));
    } else if (cmd == "stdin") {
        std::cout << std::cin.rdbuf();
    } else if (cmd == "sleep") {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atol(argv[2])));
    } else if (cmd == "quiet") {
        std::fclose(stdout);
        std::fclose(stderr);
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atol(argv[2])));
    } else if (cmd == "args") {
        for (int i = 2; i < argc; ++i)
            std::cout << "[" << argv[i] << "]\n";
    } else if (cmd == "cwd") {
        std::cout << std::filesystem::current_path().string() << "\n";
    } else if (cmd == "write") {
        if (argc > 4)
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atol(argv[4])));
        std::ofstream(argv[2], std::ios::binary) << arg(3);
    } else if (cmd == "copy") {
        std::ifstream in(argv[2], std::ios::binary);
        if (!in)
            return 1;
        std::ofstream(argv[3], std::ios::binary) << in.rdbuf();
    } else if (cmd == "touch") {
        std::ofstream(argv[2], std::ios::app);
    } else if (cmd == "barrier") {
        std::ofstream(argv[2], std::ios::app).close();
        for (int i = 0; !std::filesystem::exists(argv[3]); ++i) {
            if (i >= 200)
                return 1;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        std::ofstream(argv[4], std::ios::binary) << "ok";
    } else {
        return 64;
    }
    return 0;
}
