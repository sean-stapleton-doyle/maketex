#include "maketex/Build.h"
#include "maketex/DocumentProbe.h"
#include "maketex/StateDatabase.h"
#include "maketex/build/Containment.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

using maketex::build::checkContainment;
using maketex::build::isWithin;
namespace fs = std::filesystem;

namespace {

class ContainmentTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_containment_test"; }

    void SetUp() override
    {
        TempDirFixture::SetUp();
        m_project = m_dir / "project";
        fs::create_directories(m_project / "chapters");
        fs::create_directories(m_dir / "other");
    }

    // Symlinks need a privilege on Windows that tests may not have.
    void linkOrSkip(const fs::path& target, const fs::path& link)
    {
        std::error_code ec;
        fs::create_symlink(target, link, ec);
        if (ec)
            GTEST_SKIP() << "cannot create symlinks here: " << ec.message();
    }

    fs::path m_project;
};

constexpr const char* kDocument = "\\documentclass{article}\n\\begin{document}\nx\n\\end{document}\n";

// Stands in for pdflatex as a compromised sandbox would: whatever the
// document did, these are the .fls and .aux maketex reads back. Every
// other program "succeeds" without doing anything; launches records them.
struct ForgedEngine {
    std::string fls;
    std::string aux;
    std::mutex mutex;
    std::vector<std::string> launches;

    maketex::ProcessRunner runner()
    {
        return [this](const maketex::ProcessLaunchSpec& spec) {
            auto program = spec.argv.empty() ? std::string() : fs::path(spec.argv.front()).filename().string();
            {
                std::scoped_lock lock(mutex);
                launches.push_back(program);
            }
            if (program != "pdflatex")
                return maketex::ProcessResult { .exitCode = 0 };
            fs::path outDir = spec.workingDir;
            for (const auto& arg : spec.argv)
                if (arg.starts_with("-output-directory="))
                    outDir = arg.substr(std::string_view("-output-directory=").size());
            std::ofstream(outDir / "main.fls") << fls;
            std::ofstream(outDir / "main.aux") << aux;
            std::ofstream(outDir / "main.log") << "This is pdfTeX\n";
            std::ofstream(outDir / "main.pdf") << "%PDF-1.5\n";
            return maketex::ProcessResult { .exitCode = 0 };
        };
    }

    int launchesOf(const std::string& program)
    {
        std::scoped_lock lock(mutex);
        return static_cast<int>(std::ranges::count(launches, program));
    }
};

// Real paths, as the engine records them (macOS's temp directory is a link).
std::string real(const fs::path& path)
{
    return fs::weakly_canonical(path).string();
}

} // namespace

TEST_F(ContainmentTest, isWithinResolvesDotDotAndComparesWholeComponents)
{
    EXPECT_TRUE(isWithin(m_project, m_project));
    EXPECT_TRUE(isWithin(m_project / "chapters" / "a.tex", m_project));
    EXPECT_FALSE(isWithin(m_project / ".." / "other" / "a.tex", m_project));
    EXPECT_FALSE(isWithin(m_dir / "project2" / "a.tex", m_project)); // a shared prefix is not inside
    EXPECT_FALSE(isWithin(m_dir, m_project));
}

TEST_F(ContainmentTest, aContainedBuildPasses)
{
    auto tex = writeFile("project/main.tex", kDocument);
    EXPECT_EQ(checkContainment(m_project, tex, m_project / ".maketex"), std::nullopt);
}

TEST_F(ContainmentTest, documentOrOutputOutsideIsRefused)
{
    auto inside = writeFile("project/main.tex", kDocument);
    auto outside = writeFile("other/main.tex", kDocument);
    EXPECT_NE(checkContainment(m_project, outside, m_project / ".maketex"), std::nullopt);
    EXPECT_NE(checkContainment(m_project, inside, m_dir / "other" / "out"), std::nullopt);
}

TEST_F(ContainmentTest, symlinkLeadingOutsideIsRefused)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto secret = writeFile("other/secret.txt", "s3cret\n");
    linkOrSkip(secret, m_project / "chapters" / "evil.tex");
    auto problem = checkContainment(m_project, tex, m_project / ".maketex");
    ASSERT_TRUE(problem.has_value());
    EXPECT_EQ(*problem, "chapters/evil.tex links outside the project");
}

TEST_F(ContainmentTest, danglingSymlinkLeadingOutsideIsRefused)
{
    auto tex = writeFile("project/main.tex", kDocument);
    linkOrSkip(m_dir / "other" / "not-yet", m_project / "later.tex");
    EXPECT_NE(checkContainment(m_project, tex, m_project / ".maketex"), std::nullopt);
}

TEST_F(ContainmentTest, symlinkStayingInsideIsFine)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto chapter = writeFile("project/chapters/one.tex", "One.\n");
    linkOrSkip(chapter, m_project / "one.tex");
    EXPECT_EQ(checkContainment(m_project, tex, m_project / ".maketex"), std::nullopt);
}

// A relative target is resolved from the link's own directory, so climbing
// out with ".." is caught even though the link names no absolute path.
TEST_F(ContainmentTest, relativeSymlinkLeadingOutsideIsRefused)
{
    auto tex = writeFile("project/main.tex", kDocument);
    writeFile("other/secret.txt", "s3cret\n");
    linkOrSkip(fs::path("..") / ".." / "other" / "secret.txt", m_project / "chapters" / "evil.tex");
    auto problem = checkContainment(m_project, tex, m_project / ".maketex");
    ASSERT_TRUE(problem.has_value());
    EXPECT_EQ(*problem, "chapters/evil.tex links outside the project");
}

TEST_F(ContainmentTest, relativeSymlinksStayingInsideAreFine)
{
    auto tex = writeFile("project/main.tex", kDocument);
    writeFile("project/chapters/one.tex", "One.\n");
    linkOrSkip(fs::path("chapters") / "one.tex", m_project / "one.tex");
    // Up one level from chapters/ is still the project.
    linkOrSkip(fs::path("..") / "main.tex", m_project / "chapters" / "root.tex");
    EXPECT_EQ(checkContainment(m_project, tex, m_project / ".maketex"), std::nullopt);
}

// Fails closed: a project that cannot be listed may hide a link, so the
// build is refused rather than allowed.
TEST_F(ContainmentTest, projectThatCannotBeListedIsRefused)
{
    auto missing = m_dir / "missing";
    auto problem = checkContainment(missing, missing / "main.tex", missing / ".maketex");
    ASSERT_TRUE(problem.has_value());
    EXPECT_TRUE(problem->starts_with("cannot list the project: ")) << *problem;
}

TEST_F(ContainmentTest, texRootIsNotFollowedOutOfTheProject)
{
    writeFile("other/main.tex", kDocument);
    auto chapter = writeFile("project/chapters/one.tex", "% !TEX root = ../../other/main.tex\nOne.\n");
    EXPECT_EQ(fs::weakly_canonical(maketex::resolveRootDocument(chapter)),
        fs::weakly_canonical(m_dir / "other" / "main.tex"));
    EXPECT_EQ(maketex::resolveRootDocument(chapter, m_project), chapter);
}

TEST_F(ContainmentTest, enginesProbeDoesNotReadInputsOutsideTheProject)
{
    writeFile("other/preamble.tex", "\\usepackage{fontspec}\n");
    auto tex = writeFile("project/main.tex",
        "\\documentclass{article}\n\\input{../other/preamble}\n\\begin{document}\nx\n\\end{document}\n");
    EXPECT_EQ(maketex::detectEngine(tex).kind, maketex::EngineKind::LuaLaTeX);
    EXPECT_EQ(maketex::detectEngine(tex, m_project).kind, maketex::EngineKind::PdfLaTeX);
}

TEST_F(ContainmentTest, runBuildRefusesBeforeStartingAnything)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto secret = writeFile("other/secret.txt", "s3cret\n");
    linkOrSkip(secret, m_project / "evil.tex");

    int launches = 0;
    maketex::BuildOptions options;
    options.texFile = tex;
    options.projectRoot = m_project;
    options.processRunner = [&](const maketex::ProcessLaunchSpec&) {
        ++launches;
        return maketex::ProcessResult { .exitCode = 0 };
    };

    auto result = maketex::runBuild(options);

    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.lastError, "evil.tex links outside the project");
    EXPECT_EQ(launches, 0);
    EXPECT_FALSE(fs::exists(m_project / ".maketex"));
}

// The engine writes the .fls and .aux, so a document can forge them. A
// contained build must not hash, or read, what they name outside the
// project.

TEST_F(ContainmentTest, aForgedRecorderFileCannotMakeTheBuildHashOutsideTheProject)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto secret = writeFile("other/secret.tex", "s3cret\n");
    ForgedEngine engine;
    engine.fls = "PWD " + real(m_project) + "\nINPUT " + real(tex) + "\nINPUT " + real(secret) + "\n";
    engine.aux = "\\relax\n";
    maketex::BuildOptions options;
    options.texFile = tex;
    options.engine = maketex::EngineKind::PdfLaTeX;
    options.projectRoot = m_project;
    options.texSystemRoots = std::vector<fs::path> { };
    options.processRunner = engine.runner();

    auto result = maketex::runBuild(options);

    ASSERT_TRUE(result.success) << result.lastError;
    maketex::StateDatabase db(std::make_unique<SQLite::Database>(
                                  (options.resolvedOutputDir() / ".maketex.db").string(), SQLite::OPEN_READWRITE),
        { .projectRoot = m_project });
    // The control: the build recorded the input it was allowed to hash.
    auto inside = db.getFileState(real(tex));
    ASSERT_TRUE(inside && inside->exists);
    auto outside = db.getFileState(real(secret));
    EXPECT_TRUE(!outside || !outside->exists);
}

TEST_F(ContainmentTest, aChildAuxInsideTheProjectIsRead)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto child = writeFile("project/chapters/chapter.aux", "\\bibdata{refs}\n");
    ForgedEngine engine;
    engine.fls = "PWD " + real(m_project) + "\nINPUT " + real(tex) + "\n";
    engine.aux = "\\relax\n\\@input{" + fs::weakly_canonical(child).generic_string() + "}\n";
    maketex::BuildOptions options;
    options.texFile = tex;
    options.engine = maketex::EngineKind::PdfLaTeX;
    options.projectRoot = m_project;
    options.texSystemRoots = std::vector<fs::path> { };
    options.processRunner = engine.runner();

    maketex::runBuild(options);

    // The control for the test below: a \bibdata in a child starts bibtex.
    EXPECT_GT(engine.launchesOf("bibtex"), 0);
}

TEST_F(ContainmentTest, aForgedAuxCannotMakeTheBuildReadAChildOutsideTheProject)
{
    auto tex = writeFile("project/main.tex", kDocument);
    auto evil = writeFile("other/evil.aux", "\\bibdata{refs}\n");
    ForgedEngine engine;
    engine.fls = "PWD " + real(m_project) + "\nINPUT " + real(tex) + "\n";
    engine.aux = "\\relax\n\\@input{" + fs::weakly_canonical(evil).generic_string() + "}\n";
    maketex::BuildOptions options;
    options.texFile = tex;
    options.engine = maketex::EngineKind::PdfLaTeX;
    options.projectRoot = m_project;
    options.texSystemRoots = std::vector<fs::path> { };
    options.processRunner = engine.runner();

    maketex::runBuild(options);

    EXPECT_EQ(engine.launchesOf("bibtex"), 0);
}
