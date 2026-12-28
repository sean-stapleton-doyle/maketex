#include "maketex/Build.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

using maketex::BuildOptions;
using maketex::EngineKind;
using maketex::ProcessLaunchSpec;
using maketex::ProcessResult;
namespace fs = std::filesystem;

namespace {

class BuildProcessRunnerTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_build_runner_test"; }
};

} // namespace

TEST_F(BuildProcessRunnerTest, engineRunsThroughTheInjectedRunner)
{
    // No TeX is needed: the runner stands in for every program the build
    // starts, as a sandboxing server's would.
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\begin{document}\nx\n\\end{document}\n");
    std::mutex mutex;
    std::vector<ProcessLaunchSpec> calls;

    BuildOptions options;
    options.texFile = tex;
    options.engine = EngineKind::PdfLaTeX;
    options.processRunner = [&](const ProcessLaunchSpec& spec) {
        std::scoped_lock lock(mutex);
        calls.push_back(spec);
        return ProcessResult { .exitCode = 1, .stderrOutput = "sandbox refused" };
    };

    auto result = maketex::runBuild(options);

    EXPECT_FALSE(result.success);
    auto engine = std::ranges::find_if(calls, [](const ProcessLaunchSpec& spec) {
        return !spec.argv.empty() && spec.argv.front() == "pdflatex";
    });
    ASSERT_NE(engine, calls.end()) << calls.size() << " calls, none to pdflatex";
    EXPECT_EQ(engine->workingDir, m_dir);
    EXPECT_FALSE(fs::exists(m_dir / "main.pdf"));
}

TEST_F(BuildProcessRunnerTest, cleanEnvironmentReachesEveryLaunch)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\begin{document}\nx\n\\end{document}\n");
    std::mutex mutex;
    std::vector<ProcessLaunchSpec> calls;

    BuildOptions options;
    options.texFile = tex;
    options.engine = EngineKind::PdfLaTeX;
    options.inheritEnvironment = false;
    options.processRunner = [&](const ProcessLaunchSpec& spec) {
        std::scoped_lock lock(mutex);
        calls.push_back(spec);
        return ProcessResult { .exitCode = 1 };
    };

    maketex::runBuild(options);

    ASSERT_FALSE(calls.empty());
    for (const auto& spec : calls)
        EXPECT_FALSE(spec.inheritEnvironment) << spec.argv.front();
}

TEST_F(BuildProcessRunnerTest, outputCapReachesEveryLaunch)
{
    auto tex = writeFile("main.tex", "\\documentclass{article}\n\\begin{document}\nx\n\\end{document}\n");
    std::mutex mutex;
    std::vector<ProcessLaunchSpec> calls;

    BuildOptions options;
    options.texFile = tex;
    options.engine = EngineKind::PdfLaTeX;
    options.maxProcessOutputBytes = 1 << 20;
    options.processRunner = [&](const ProcessLaunchSpec& spec) {
        std::scoped_lock lock(mutex);
        calls.push_back(spec);
        return ProcessResult { .exitCode = 1 };
    };

    maketex::runBuild(options);

    ASSERT_FALSE(calls.empty());
    for (const auto& spec : calls) {
        EXPECT_EQ(spec.limits.maxOutputBytes, std::optional<std::size_t>(1 << 20)) << spec.argv.front();
        EXPECT_TRUE(spec.inheritEnvironment) << "the cap alone must not clear the environment";
    }
}

TEST_F(BuildProcessRunnerTest, droppedOutputIsReported)
{
    BuildOptions options;
    options.texFile = writeFile("main.tex", "\\documentclass{article}\n\\begin{document}\nx\n\\end{document}\n");
    options.engine = EngineKind::PdfLaTeX;
    options.maxProcessOutputBytes = 1024;
    for (bool truncated : { false, true }) {
        options.processRunner = [&](const ProcessLaunchSpec&) {
            return ProcessResult { .exitCode = 1, .outputTruncated = truncated };
        };
        EXPECT_EQ(maketex::runBuild(options).outputTruncated, truncated);
    }
}
