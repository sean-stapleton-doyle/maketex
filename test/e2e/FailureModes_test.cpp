// Ways a build fails that only show up end to end.

#include "E2eSupport.h"

#include "maketex/Process.h"

#include <chrono>
#include <csignal>
#include <thread>

using namespace maketex::e2e;
namespace fs = std::filesystem;

namespace {

class FailureModesTest : public E2eTest { };

} // namespace

TEST_F(FailureModesTest, documentThatNeverConvergesHitsThePassLimit)
{
    // Every pass writes a different .aux (a counter of runs), so the build
    // can never settle.
    auto dir = project("restless");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\makeatletter\n\\providecommand\\runs{0}\n"
        "\\AtEndDocument{\\immediate\\write\\@auxout{\\gdef\\string\\runs{\\the\\numexpr\\runs+1\\relax}}}\n"
        "\\makeatother\n\\begin{document}\nRun \\runs.\n\\end{document}\n");
    auto r = m_cli->run({ "--max-passes", "3" }, dir);
    EXPECT_EQ(r.exitCode, 1);
    EXPECT_TRUE(contains(r.err, "did not converge after 3 passes")) << r.err;

    // And it is never reported up to date afterwards.
    EXPECT_FALSE(contains(m_cli->run({ "--max-passes", "3" }, dir).out, "up to date"));
}

TEST_F(FailureModesTest, missingFigureIsReportedAtItsLine)
{
    auto dir = project("nofig");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\usepackage{graphicx}\n\\begin{document}\n"
        "Text.\n\\includegraphics{missing-figure}\n\\end{document}\n");
    auto r = m_cli->run({ }, dir);
    EXPECT_EQ(r.exitCode, 1);
    EXPECT_TRUE(contains(r.err, "main.tex:5")) << r.err;
    EXPECT_TRUE(contains(r.err, "missing-figure")) << r.err;
    EXPECT_FALSE(contains(r.err, "hint: install")) << "a user's file is not a package: " << r.err;
}

TEST_F(FailureModesTest, stoppedBuildExitsWithTheSignalAndLeavesNoEngine)
{
    auto dir = project("stopped");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\n\\def\\x{\\x}\\x\n\\end{document}\n");
    std::vector<std::string> argv { CliRunner::binary().string() };
    auto env = m_cli->environment();
    maketex::Process build(argv, dir, env);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!fs::exists(dir / ".maketex" / "main.log") && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stopMaketexAlone(build);
    auto result = build.wait();

    EXPECT_EQ(result.exitCode, stoppedExitCode());
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_FALSE(engineRunningIn(dir)) << "the engine outlived maketex";
}

#ifndef _WIN32
TEST_F(FailureModesTest, noEngineSurvivesASecondCtrlCOrCtrlBackslash)
{
    // An engine that ignores a polite request to stop.
    FakeToolchain fakes(m_sandbox / "fakes");
    fakes.add("pdflatex", "trap '' TERM INT QUIT\necho $$ > \"$ENGINE_PID\"\nwhile :; do sleep 1; done");
    m_cli->prependPath(fakes.dir());
    const auto pidFile = m_sandbox / "engine.pid";
    m_cli->setEnv("ENGINE_PID", pidFile.string());

    auto dir = project("stubborn");
    write(dir / "main.tex", kHello);
    std::vector<std::string> argv { CliRunner::binary().string() };
    auto env = m_cli->environment();

    struct Case {
        int first;
        int second; // 0 for none
        int exitCode;
    };
    for (const auto& c : { Case { SIGINT, SIGINT, 130 }, Case { SIGQUIT, 0, 131 } }) {
        SCOPED_TRACE(c.exitCode);
        fs::remove(pidFile);
        maketex::Process build(argv, dir, env);
        pid_t engine = 0;
        for (int i = 0; engine == 0 && i < 600; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            std::ifstream(pidFile) >> engine;
        }
        ASSERT_GT(engine, 0) << "the engine never started";

        ::kill(build.id(), c.first);
        if (c.second != 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            ::kill(build.id(), c.second);
        }
        auto result = build.wait({ .timeout = std::chrono::seconds(20) });
        EXPECT_EQ(result.exitCode, c.exitCode);

        bool gone = false;
        for (int i = 0; !gone && i < 100; ++i) {
            // Asked of ps, as a killed orphan nobody reaped still has a pid.
            auto state = maketex::Process(std::vector<std::string> { "ps", "-o", "stat=", "-p", std::to_string(engine) }).wait();
            gone = state.exitCode != 0 || state.stdoutOutput.starts_with("Z");
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        EXPECT_TRUE(gone) << "the engine outlived maketex";
        ::kill(-engine, SIGKILL);
    }
}
#endif

TEST_F(FailureModesTest, aBuildWaitingForAnotherSaysSoAndCanBeStopped)
{
    auto dir = project("queued");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\n\\def\\x{\\x}\\x\n\\end{document}\n");
    std::vector<std::string> argv { CliRunner::binary().string() };
    auto env = m_cli->environment();
    maketex::Process first(argv, dir, env);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!fs::exists(dir / ".maketex" / "main.log") && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    maketex::Process second(argv, dir, env);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    stopMaketexAlone(second);
    auto result = second.wait({ .timeout = std::chrono::seconds(10) });

    EXPECT_FALSE(result.timedOut) << "the wait ignored the signal";
    EXPECT_EQ(result.exitCode, stoppedExitCode());
    EXPECT_TRUE(contains(result.stderrOutput, "waiting for another build of main.tex")) << result.stderrOutput;
    stopMaketexAlone(first);
    first.wait();
}

TEST_F(FailureModesTest, aDocumentThatLostItsPagesHasNoPdf)
{
    for (const std::string engine : { "pdflatex", "xelatex", "lualatex" }) {
        if (!maketex::integration::hasProgram(engine))
            continue;
        SCOPED_TRACE(engine);
        auto dir = project("empty-" + engine);
        write(dir / "main.tex", kHello);
        for (const std::vector<std::string>& out : { std::vector<std::string> { }, { "-o", "out" } }) {
            auto with = [&](std::vector<std::string> args) {
                args.insert(args.end(), { "--engine", engine });
                args.insert(args.end(), out.begin(), out.end());
                return m_cli->run(args, dir);
            };
            write(dir / "main.tex", kHello);
            ASSERT_EQ(with({ }).exitCode, 0);
            write(dir / "main.tex", "\\documentclass{article}\n\\begin{document}\n\\end{document}\n");

            auto r = with({ "--format", "json" });
            EXPECT_EQ(r.exitCode, 0) << r.err;
            EXPECT_TRUE(contains(r.out, "\"pdf\": null")) << r.out;
            EXPECT_TRUE(contains(r.out, "main.tex produced no pages")) << r.out;
        }
        EXPECT_FALSE(fs::exists(dir / "out" / "main.pdf"));
    }
}

TEST_F(FailureModesTest, aPdfThatCannotBePublishedIsReported)
{
    auto dir = project("blocked");
    write(dir / "main.tex", kHello);
    fs::create_directories(dir / "main.pdf");

    for (int run = 0; run < 2; ++run) { // the second is up to date
        auto r = m_cli->run({ }, dir);
        EXPECT_EQ(r.exitCode, 0);
        EXPECT_TRUE(contains(r.err, "cannot write main.pdf")) << r.err;
        EXPECT_TRUE(contains(r.err, ".maketex/main.pdf")) << r.err;
    }
    EXPECT_EQ(m_cli->run({ "--warnings-as-errors" }, dir).exitCode, 1);
}

TEST_F(FailureModesTest, aDamagedStateDatabaseIsReplaced)
{
    auto dir = project("damaged");
    write(dir / "main.tex", kHello);
    ASSERT_EQ(m_cli->run({ }, dir).exitCode, 0);
    write(dir / ".maketex" / ".maketex.db", std::string(300, 'g'));

    auto r = m_cli->run({ }, dir);
    EXPECT_EQ(r.exitCode, 0) << r.err;
    EXPECT_TRUE(contains(r.err, "build state was damaged")) << r.err;
    EXPECT_TRUE(contains(m_cli->run({ }, dir).out, "up to date"));
}

TEST_F(FailureModesTest, toolsThatCannotStartTogetherFailCleanly)
{
    auto dir = project("tools");
    write(dir / "main.tex", kHello);
    write(dir / "t.sh", "not executable\n");
    const auto tool = (dir / "t.sh").generic_string();
    std::string config;
    for (const std::string name : { "one", "two" })
        config += "[[tool]]\nname = \"" + name + "\"\ncommand = [\"" + tool
            + "\"]\ntriggers = [\".aux\"]\noutputs = [\"." + name + "\"]\n";
    write(dir / "maketex.toml", config);

    auto r = m_cli->run({ }, dir);
    EXPECT_EQ(r.exitCode, 3) << r.err;
    EXPECT_TRUE(contains(r.err, "t.sh")) << r.err;
}

TEST_F(FailureModesTest, aRelativeConfigPathResolvesThePathsInIt)
{
    auto dir = project("relconfig");
    fs::create_directories(dir / "proj" / "styles");
    write(dir / "proj" / "styles" / "local.sty", "\\ProvidesPackage{local}\n");
    write(dir / "proj" / "main.tex",
        "\\documentclass{article}\n\\usepackage{local}\n\\begin{document}\nHi.\n\\end{document}\n");
    write(dir / "proj" / "maketex.toml", "texinputs = [\"styles\"]\n");

    auto r = m_cli->run({ "proj/main.tex", "--config", "proj/maketex.toml", "--no-install-missing" }, dir);
    EXPECT_EQ(r.exitCode, 0) << r.err;
}
