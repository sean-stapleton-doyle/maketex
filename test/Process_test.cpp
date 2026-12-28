#include "maketex/Process.h"

#include "maketex/Launch.h"
#include "maketex/ToolInvocation.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <cstdlib>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include <csignal>

#ifndef _WIN32
#include <sys/types.h>
#endif

using maketex::Process;
namespace fs = std::filesystem;

namespace {

std::vector<std::string> child(std::vector<std::string> args)
{
    return maketex::test_utils::processChild(std::move(args));
}

} // namespace

TEST(Process, exitZeroOnSuccess)
{
    Process p(child({ "exit", "0" }));
    EXPECT_EQ(p.wait().exitCode, 0);
}

TEST(Process, exitCodeIsPassedThrough)
{
    EXPECT_EQ(Process(child({ "exit", "1" })).wait().exitCode, 1);
    EXPECT_EQ(Process(child({ "exit", "42" })).wait().exitCode, 42);
}

TEST(Process, capturesStdout)
{
    auto r = Process(child({ "out", "hello world" })).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput, "hello world\n");
    EXPECT_TRUE(r.stderrOutput.empty());
}

TEST(Process, capturesStderr)
{
    auto r = Process(child({ "err", "err" })).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_TRUE(r.stdoutOutput.empty());
    EXPECT_EQ(r.stderrOutput, "err\n");
}

TEST(Process, capturesBothStreams)
{
    auto r = Process(child({ "both", "out", "err" })).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput, "out\n");
    EXPECT_EQ(r.stderrOutput, "err\n");
}

TEST(Process, idIsTheChildsOwnProcessId)
{
    Process p(child({ "pid" }));
    auto id = p.id();
    auto r = p.wait();
    ASSERT_EQ(r.exitCode, 0) << r.stderrOutput;
    EXPECT_GT(id, 0);
    EXPECT_EQ(r.stdoutOutput, std::to_string(id) + "\n");
}

TEST(Process, argumentsArriveExactlyAsGiven)
{
    // Windows passes one command line the child splits again: quoting
    // must survive spaces, quotes, and backslashes before a quote or the end.
    std::vector<std::string> args { "plain", "two words", "", "a\"quote", "back\\slash",
        "trailing\\", "C:\\Program Files\\", "tab\there", "-interaction=nonstopmode",
        "caf\xc3\xa9" };
    std::vector<std::string> argv { "args" };
    argv.insert(argv.end(), args.begin(), args.end());
    auto r = Process(child(argv)).wait();
    ASSERT_EQ(r.exitCode, 0) << r.stderrOutput;
    std::string expected;
    for (const auto& a : args)
        expected += "[" + a + "]\n";
    EXPECT_EQ(r.stdoutOutput, expected);
}

TEST(Process, startsInTheWorkingDirectory)
{
    // A directory of our own, not the shared temp directory itself.
    maketex::test_utils::ScopedTempDir scratch("maketex_process_cwd");
    auto dir = fs::canonical(scratch.path());
    auto r = Process(child({ "cwd" }), dir).wait();
    ASSERT_EQ(r.exitCode, 0);
    std::string out = r.stdoutOutput;
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    EXPECT_EQ(fs::canonical(out), dir);
}

TEST(Process, describesHowAProcessEnded)
{
    using maketex::describeExit;
    EXPECT_EQ(describeExit(1, { }), "exited with code 1");
    EXPECT_EQ(describeExit(-1, { }), "exited with code -1");
    EXPECT_EQ(describeExit(-1, SIGSEGV), "crashed (segmentation fault)");
    EXPECT_EQ(describeExit(-1, 63), "was stopped by signal 63");
    // What Windows reports for a crash.
    EXPECT_EQ(describeExit(static_cast<int>(0xC0000005U), { }), "crashed (access violation, 0xC0000005)");
    EXPECT_EQ(describeExit(static_cast<int>(0xC0000001U), { }), "crashed (0xC0000001)");
    EXPECT_FALSE(maketex::endedAbnormally(255, { }));
    EXPECT_FALSE(maketex::endedAbnormally(-1, { }));
}

TEST(Process, killTerminatesProcess)
{
    Process p(child({ "sleep", "100000" }));
    p.kill();
    auto r = p.wait();
    EXPECT_EQ(r.exitCode, -1); // killed, not a normal exit
}

TEST(Process, destructorDoesNotHangOnRunningProcess)
{
    // A destructor that fails to end the process hangs the runner, which
    // is itself the failure signal.
    Process p(child({ "sleep", "100000" }));
}

TEST(Process, throwsOnBadExecutable)
{
    EXPECT_THROW(Process(std::vector<std::string> { "/nonexistent/binary" }), std::system_error);
}

TEST(Process, largeOutput)
{
    // More than any pipe buffer: both streams must be drained while it runs.
    auto r = Process(child({ "bytes", "1048576" })).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput.size(), 1024UL * 1024UL);
}

TEST(Process, outputBeyondTheLimitIsDroppedWhileThePipeDrains)
{
    // 8 MiB is far past any pipe buffer: the child finishes only because
    // the excess is still read and thrown away.
    auto r = Process(child({ "bytes", "8388608" })).wait({ .maxOutputBytes = 65536 });
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_TRUE(r.outputTruncated);
    EXPECT_LT(r.stdoutOutput.size(), 65536u + 100u);
    EXPECT_NE(r.stdoutOutput.find("bytes of output omitted"), std::string::npos);
}

TEST(Process, outputWithinTheLimitIsUntouched)
{
    auto r = Process(child({ "out", "hello" })).wait({ .maxOutputBytes = 65536 });
    EXPECT_FALSE(r.outputTruncated);
    EXPECT_EQ(r.stdoutOutput, "hello\n");
}

TEST(Process, extraEnvAppendsNewVariable)
{
    std::vector<std::pair<std::string, std::string>> env { { "MAKETEX_TEST_VAR", "hello" } };
    auto r = Process(child({ "env", "MAKETEX_TEST_VAR" }), { }, env).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput, "hello\n");
}

TEST(Process, extraEnvOverridesInheritedVariable)
{
    // PATH is always inherited; the override must replace it, not add a
    // second PATH the child might read instead.
    std::vector<std::pair<std::string, std::string>> env { { "PATH", "maketex-test-path" } };
    auto r = Process(child({ "env", "PATH" }), { }, env).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput, "maketex-test-path\n");
}

TEST(Process, emptyExtraEnvInheritsEnvironment)
{
    auto r = Process(child({ "env", "PATH" })).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_NE(r.stdoutOutput, "<unset>\n");
}

TEST(Process, cleanEnvironmentPassesOnlyExtraEnv)
{
    // A server's secrets must not reach the document's code.
    maketex::test_utils::ScopedEnv secret("MAKETEX_TEST_SECRET", "s3cret");
    std::vector<std::pair<std::string, std::string>> env { { "MAKETEX_TEST_VAR", "kept" } };
#ifdef _WIN32
    if (const char* root = std::getenv("SystemRoot"))
        env.emplace_back("SystemRoot", root); // Windows programs need it to start
#endif
    auto hidden = Process(child({ "env", "MAKETEX_TEST_SECRET" }), { }, env, false).wait();
    EXPECT_EQ(hidden.exitCode, 0);
    EXPECT_EQ(hidden.stdoutOutput, "<unset>\n");

    auto kept = Process(child({ "env", "MAKETEX_TEST_VAR" }), { }, env, false).wait();
    EXPECT_EQ(kept.stdoutOutput, "kept\n");
}

TEST(Process, cleanEnvironmentWithNoVariablesStillRuns)
{
    auto r = Process(child({ "env", "PATH" }), { }, { }, false).wait();
    EXPECT_EQ(r.exitCode, 0);
    EXPECT_EQ(r.stdoutOutput, "<unset>\n");
}

#ifndef _WIN32
namespace {

// Gone, or dead and waiting to be reaped. A killed orphan is reparented to
// PID 1, and in a container whose PID 1 never reaps (GitHub's job
// containers run `tail -f /dev/null`) it stays a zombie, which kill(pid, 0)
// still finds.
bool processStopped(pid_t pid)
{
    if (::kill(pid, 0) != 0)
        return true;
#ifdef __linux__
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    std::getline(stat, line);
    auto close = line.rfind(')'); // the command name may hold spaces
    return close != std::string::npos && close + 2 < line.size() && line[close + 2] == 'Z';
#else
    return false;
#endif
}

} // namespace

TEST(ProcessTest, reportsTheSignalThatEndedTheProcess)
{
    std::vector<std::string> args { "/bin/sh", "-c", "kill -KILL $$" };
    auto r = Process(args).wait();
    EXPECT_EQ(r.exitCode, -1);
    EXPECT_EQ(r.termSignal, SIGKILL);
    EXPECT_TRUE(maketex::describeExit(r.exitCode, r.termSignal).contains("memory"));
    EXPECT_FALSE(Process(child({ "exit", "3" })).wait().termSignal.has_value());
}

TEST(ProcessTest, timeoutAlsoStopsWhatTheProcessStarted)
{
    // TeX's shell-escape commands (epstopdf, gs, pygmentize) must not
    // outlive a timed-out build. The shell prints its background child's
    // pid, then waits on it.
    using namespace std::chrono_literals;
    std::vector<std::string> args { "/bin/sh", "-c", "sleep 30 & echo $!; wait" };
    auto r = Process(args).wait({ .timeout = 500ms });
    ASSERT_TRUE(r.timedOut);
    const pid_t grandchild = std::stoi(r.stdoutOutput);

    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!processStopped(grandchild) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(20ms);
    EXPECT_TRUE(processStopped(grandchild)) << "grandchild " << grandchild << " survived";
}

TEST(ProcessTest, cancellationKillsAGroupThatIgnoresSigterm)
{
    // The shell and its sleep both ignore SIGTERM, so only the SIGKILL
    // after the grace period stops them.
    using namespace std::chrono_literals;
    std::vector<std::string> args { "/bin/sh", "-c", "trap '' TERM; sleep 30 & echo $!; wait" };
    Process p(args);
    std::stop_source stop;
    std::jthread canceller([&] {
        std::this_thread::sleep_for(300ms);
        stop.request_stop();
    });
    auto r = p.wait({ .stop = stop.get_token() });
    ASSERT_TRUE(r.cancelled);
    const pid_t grandchild = std::stoi(r.stdoutOutput);
    auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!processStopped(grandchild) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(20ms);
    EXPECT_TRUE(processStopped(grandchild)) << "grandchild " << grandchild << " survived";
}
#endif

TEST(ProcessTest, timeoutKillsAHungProcess)
{
    using namespace std::chrono_literals;
    auto start = std::chrono::steady_clock::now();
    auto result = Process(child({ "sleep", "30000" })).wait({ .timeout = 200ms });
    auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_TRUE(result.timedOut);
    EXPECT_EQ(result.exitCode, -1);
    EXPECT_LT(elapsed, 5s);
}

TEST(ProcessTest, stopTokenCancelsTheProcess)
{
    using namespace std::chrono_literals;
    std::stop_source stop;
    std::jthread canceller([&] {
        std::this_thread::sleep_for(100ms);
        stop.request_stop();
    });
    auto result = Process(child({ "sleep", "30000" })).wait({ .stop = stop.get_token() });

    EXPECT_TRUE(result.cancelled);
    EXPECT_FALSE(result.timedOut);
}

TEST(ProcessTest, limitsHoldAfterTheProcessClosesItsOutput)
{
    using namespace std::chrono_literals;
    // The limits must be reached after the output is closed: start the
    // child once first, as its first start can be slow, and allow a second.
    EXPECT_EQ(Process(child({ "quiet", "0" })).wait().exitCode, 0);
    auto start = std::chrono::steady_clock::now();
    auto late = Process(child({ "quiet", "20000" })).wait({ .timeout = 1s });
    EXPECT_TRUE(late.timedOut);
    EXPECT_EQ(late.exitCode, -1);

    std::stop_source stop;
    std::jthread canceller([&] {
        std::this_thread::sleep_for(1s);
        stop.request_stop();
    });
    auto stopped = Process(child({ "quiet", "20000" })).wait({ .stop = stop.get_token() });
    EXPECT_TRUE(stopped.cancelled);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 10s);

    // Without a limit, or within one, its exit is still waited for.
    EXPECT_EQ(Process(child({ "quiet", "200" })).wait().exitCode, 0);
    EXPECT_EQ(Process(child({ "quiet", "200" })).wait({ .timeout = 20s }).exitCode, 0);
}

TEST(ProcessTest, stdinIsNotTheTerminal)
{
    // Copying stdin from /dev/null (NUL on Windows) ends at once, with no
    // output, instead of waiting on the user's terminal.
    auto result = Process(child({ "stdin" })).wait({ .timeout = std::chrono::seconds(5) });
    EXPECT_FALSE(result.timedOut);
    EXPECT_EQ(result.exitCode, 0);
    EXPECT_TRUE(result.stdoutOutput.empty());
}

#ifdef _WIN32
// TeX Live's tlmgr is tlmgr.bat: batch files run through cmd.exe, with
// every argument quoted so cmd's metacharacters stay literal.
class BatchFileTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_batch_test"; }
};

TEST_F(BatchFileTest, runsWithArgumentsKeptLiteral)
{
    // %1 is the argument as cmd received it, quotes included (the batch's
    // own `echo %~1` would strip them and run a&b as two commands).
    auto bat = m_dir / "echoargs.bat";
    std::ofstream(bat) << "@echo off\r\necho [%1]\r\necho [%2]\r\nexit /b 3\r\n";
    auto r = Process(std::vector<std::string> { bat.string(), "two words", "a&b|c>d" }, m_dir).wait();
    EXPECT_EQ(r.exitCode, 3) << r.stderrOutput;
    EXPECT_EQ(r.stdoutOutput, "[\"two words\"]\r\n[\"a&b|c>d\"]\r\n");
    // Nothing ran as a command: > made no file.
    EXPECT_EQ(std::distance(fs::directory_iterator(m_dir), fs::directory_iterator { }), 1);
}

TEST_F(BatchFileTest, refusesArgumentsCmdCannotQuote)
{
    auto bat = m_dir / "noop.bat";
    std::ofstream(bat) << "@echo off\r\n";
    EXPECT_THROW(Process(std::vector<std::string> { bat.string(), "%PATH%" }), std::invalid_argument);
    EXPECT_THROW(Process(std::vector<std::string> { bat.string(), "say \"hi\"" }), std::invalid_argument);
}
#endif

TEST(LaunchProcessTest, missingProgramIsReportedNotThrown)
{
    std::vector<std::string> args { "maketex-no-such-program-xyz" };
    auto result = maketex::launchProcess(args, { }, maketex::InvokerKind::Biber,
        maketex::ToolInvocation { });
    EXPECT_TRUE(result.notFound);
    EXPECT_EQ(result.exitCode, 127);
    EXPECT_EQ(result.program, "maketex-no-such-program-xyz");
}
