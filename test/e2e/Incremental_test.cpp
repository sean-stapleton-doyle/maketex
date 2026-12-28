// Everyday edit-and-rebuild cycles through the real binary: each pins how
// much work maketex does, read from its own report.

#include "E2eSupport.h"

#include <thread>

using namespace maketex::e2e;
namespace fs = std::filesystem;

namespace {

// Two valid 1×1 PNGs (red, blue) — a figure that changes.
const std::string kRedPng { "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x01\x00\x00\x00\x01\x08\x02\x00\x00\x00\x90\x77\x53\xde\x00\x00\x00\x0c\x49\x44\x41\x54\x78\x9c\x63\xf8\xcf\xc0\x00\x00\x03\x01\x01\x00\xc9\xfe\x92\xef\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 69 };
const std::string kBluePng { "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x01\x00\x00\x00\x01\x08\x02\x00\x00\x00\x90\x77\x53\xde\x00\x00\x00\x0c\x49\x44\x41\x54\x78\x9c\x63\x60\x60\xf8\x0f\x00\x01\x03\x01\x00\x08\x89\xc2\xec\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 69 };

class IncrementalCliTest : public E2eTest {
protected:
    // Builds dir (must succeed) and returns the summary line.
    std::string build(const fs::path& dir, std::vector<std::string> args = { })
    {
        auto r = m_cli->run(args, dir);
        EXPECT_EQ(r.exitCode, 0) << r.out << r.err;
        return r.out;
    }
};

} // namespace

TEST_F(IncrementalCliTest, editingAFigureRebuilds)
{
    auto dir = project("figure");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\usepackage{graphicx}\n\\begin{document}\n"
        "\\includegraphics{fig}\n\\end{document}\n");
    write(dir / "fig.png", kRedPng);
    build(dir);
    EXPECT_TRUE(contains(build(dir), "up to date"));

    write(dir / "fig.png", kBluePng);
    EXPECT_TRUE(contains(build(dir), "done in 1 pass"));
}

TEST_F(IncrementalCliTest, newSectionInATocDocumentTakesTwoPasses)
{
    auto dir = project("toc");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\n\\tableofcontents\n"
        "\\section{One}\nText.\n\\end{document}\n");
    build(dir);

    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\n\\tableofcontents\n"
        "\\section{One}\nText.\n\\section{Two}\nMore.\n\\end{document}\n");
    EXPECT_TRUE(contains(build(dir), "done in 2 passes"));
}

TEST_F(IncrementalCliTest, proseEditInAnIncludedChapterIsOnePass)
{
    auto dir = project("chapters");
    write(dir / "main.tex",
        "\\documentclass{book}\n\\begin{document}\n\\include{chapters/one}\n\\end{document}\n");
    write(dir / "chapters" / "one.tex", "\\chapter{One}\nFirst draft.\n");
    build(dir);

    write(dir / "chapters" / "one.tex", "\\chapter{One}\nSecond draft.\n");
    EXPECT_TRUE(contains(build(dir), "done in 1 pass"));
}

TEST_F(IncrementalCliTest, newIndexEntryRerunsMakeindex)
{
    if (!maketex::integration::hasProgram("makeindex"))
        GTEST_SKIP() << "not installed: makeindex";
    auto dir = project("index");
    auto doc = [](const std::string& extra) {
        return "\\documentclass{article}\n\\usepackage{makeidx}\n\\makeindex\n"
               "\\begin{document}\nAlpha\\index{alpha}. "
            + extra + "\n\\printindex\n\\end{document}\n";
    };
    write(dir / "main.tex", doc(""));
    build(dir);

    write(dir / "main.tex", doc("Beta\\index{beta}."));
    build(dir);
    std::ifstream ind(dir / ".maketex" / "main.ind");
    std::string content((std::istreambuf_iterator<char>(ind)), { });
    EXPECT_TRUE(contains(content, "beta")) << content;
}

TEST_F(IncrementalCliTest, rejectedIndexEntriesAreReportedUntilTheyAreFixed)
{
    if (!maketex::integration::hasProgram("makeindex"))
        GTEST_SKIP() << "not installed: makeindex";
    auto dir = project("badindex");
    auto doc = [](const std::string& entry) {
        return "\\documentclass{article}\n\\usepackage{makeidx}\n\\makeindex\n\\begin{document}\n"
               "Alpha\\index{alpha}\\index{"
            + entry + "}.\n\\printindex\n\\end{document}\n";
    };
    write(dir / "main.tex", doc("a!b!c!d"));
    for (int run = 0; run < 2; ++run) { // the second is up to date
        auto r = m_cli->run({ }, dir);
        EXPECT_EQ(r.exitCode, 0) << r.err;
        EXPECT_TRUE(contains(r.err, "a!b!c!d")) << run << r.err;
    }
    write(dir / "main.tex", doc("a!b!c"));
    EXPECT_FALSE(contains(m_cli->run({ }, dir).err, "index entry"));
}

TEST_F(IncrementalCliTest, deletedPdfIsRepublishedWithoutRebuilding)
{
    auto dir = project("republish");
    write(dir / "main.tex", kHello);
    build(dir);
    fs::remove(dir / "main.pdf");

    EXPECT_TRUE(contains(build(dir), "up to date"));
    EXPECT_TRUE(fs::exists(dir / "main.pdf"));
}

TEST_F(IncrementalCliTest, externallyModifiedPdfIsRepublishedWithoutRebuilding)
{
    auto dir = project("republish-corrupt");
    write(dir / "main.tex", kHello);
    build(dir);

    // Overwrite the published PDF externally; the published_stamp check must
    // notice the mismatch and restore the real PDF without re-running TeX.
    write(dir / "main.pdf", "corrupted");
    EXPECT_TRUE(contains(build(dir), "up to date"));
    std::ifstream pdf(dir / "main.pdf", std::ios::binary);
    std::string header(5, '\0');
    pdf.read(header.data(), 5);
    EXPECT_EQ(header, "%PDF-");
}

TEST_F(IncrementalCliTest, deletedStateDirectoryRebuildsOnce)
{
    auto dir = project("fresh");
    write(dir / "main.tex", kHello);
    build(dir);
    fs::remove_all(dir / ".maketex");

    EXPECT_TRUE(contains(build(dir), "done in 1 pass"));
    EXPECT_TRUE(contains(build(dir), "up to date"));
}

TEST_F(IncrementalCliTest, concurrentBuildsOfOneDocumentBothSucceed)
{
    // A watch session and a manual build: the per-document lock makes them
    // take turns instead of writing the same .aux and PDF at once.
    auto dir = project("concurrent");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\n\\section{A}\\label{a}\nSee \\ref{a}.\n\\end{document}\n");
    CliResult first;
    CliResult second;
    std::thread a([&] { first = m_cli->run({ }, dir); });
    std::thread b([&] { second = m_cli->run({ }, dir); });
    a.join();
    b.join();

    EXPECT_EQ(first.exitCode, 0) << first.err;
    EXPECT_EQ(second.exitCode, 0) << second.err;
    EXPECT_TRUE(contains(build(dir), "up to date"));
}

TEST_F(IncrementalCliTest, warningsAreRepeatedUntilTheyAreFixed)
{
    if (!maketex::integration::hasProgram("bibtex"))
        GTEST_SKIP() << "not installed: bibtex";
    auto dir = project("replay");
    write(dir / "refs.bib", "@article{a, author={Ada}, title={Notes}, journal={J}}\n");
    write(dir / "main.tex",
        "\\documentclass{article}\n\\begin{document}\nSee \\cite{a} and \\ref{gone}.\n"
        "\\bibliographystyle{plain}\n\\bibliography{refs}\n\\end{document}\n");

    // The second run is up to date; the policy still sees what it skipped.
    for (int run = 0; run < 2; ++run) {
        auto r = m_cli->run({ }, dir);
        EXPECT_EQ(r.exitCode, 0) << r.out << r.err;
        EXPECT_TRUE(contains(r.err, "gone")) << run << r.err;
        EXPECT_TRUE(contains(r.err, "empty year")) << run << r.err;
    }
    for (int run = 0; run < 2; ++run) {
        auto r = m_cli->run({ "--warnings-as-errors" }, dir);
        EXPECT_EQ(r.exitCode, 1) << run << r.out << r.err;
        EXPECT_TRUE(contains(r.err, "empty year")) << run << r.err;
    }

    write(dir / "refs.bib",
        "@article{a, author={Ada}, title={Notes}, journal={J}, year={1843}}\n");
    auto fixed = m_cli->run({ }, dir);
    EXPECT_EQ(fixed.exitCode, 0) << fixed.out << fixed.err;
    EXPECT_FALSE(contains(fixed.err, "empty year")) << fixed.err;
    EXPECT_TRUE(contains(fixed.err, "gone")) << fixed.err;
}
