#include "PackageHints.h"

#include <gtest/gtest.h>

using maketex::Diagnostic;
using maketex::cli::installHint;
using maketex::cli::PackageLookup;
using maketex::cli::packageProviding;
using maketex::cli::TexDistribution;

namespace {

// A lookup that must not be consulted.
const PackageLookup kNoLookup = [](const std::string& file) -> std::optional<std::string> {
    ADD_FAILURE() << "unexpected lookup of " << file;
    return std::nullopt;
};

} // namespace

TEST(PackageHints, knownFilesNeedNoLookup)
{
    EXPECT_EQ(packageProviding("tikz.sty", kNoLookup), "pgf");
    EXPECT_EQ(packageProviding("makeglossaries", kNoLookup), "glossaries");
}

TEST(PackageHints, unknownFilesAreLookedUp)
{
    PackageLookup lookup = [](const std::string& file) -> std::optional<std::string> {
        return file == "fancyhdr.sty" ? std::optional<std::string>("fancyhdr") : std::nullopt;
    };
    EXPECT_EQ(packageProviding("fancyhdr.sty", lookup), "fancyhdr");
}

TEST(PackageHints, texLiveSuggestsTlmgr)
{
#ifdef _WIN32
    const std::string tlmgr = "tlmgr"; // from an administrator terminal: no sudo on Windows
#else
    const std::string tlmgr = "sudo tlmgr";
#endif
    EXPECT_EQ(installHint("minted.sty", TexDistribution::TexLive, kNoLookup),
        "install it: " + tlmgr + " install minted");
    EXPECT_EQ(installHint("biber", TexDistribution::TexLive, kNoLookup),
        "install it: " + tlmgr + " install biber");
}

TEST(PackageHints, aTexPackageGoesWhereAnInstallWouldPutIt)
{
    using maketex::cli::InstallDestination;
    using maketex::cli::InstallTarget;
    EXPECT_EQ(installHint("minted.sty", TexDistribution::TexLive, kNoLookup, InstallDestination { }),
        "install it: maketex --install-missing");
    EXPECT_EQ(installHint("minted.sty", TexDistribution::TexLive, kNoLookup, { .target = InstallTarget::User }),
        "install it: maketex --install-missing");
    EXPECT_EQ(installHint("minted.sty", TexDistribution::TexLive, kNoLookup, { .target = InstallTarget::Project }),
        "install it into this project: maketex --install-missing");
    EXPECT_EQ(installHint("minted.sty", TexDistribution::TexLive, kNoLookup, { .target = InstallTarget::System }),
        installHint("minted.sty", TexDistribution::TexLive, kNoLookup));
    // Programs need the TeX installation, and other distributions their own tools.
    EXPECT_EQ(installHint("biber", TexDistribution::TexLive, kNoLookup, InstallDestination { }),
        installHint("biber", TexDistribution::TexLive, kNoLookup));
    EXPECT_EQ(installHint("minted.sty", TexDistribution::MiKTeX, kNoLookup, InstallDestination { }),
        "install it: miktex packages install minted");
}

TEST(PackageHints, texLiveFallsBackToTlmgrSearch)
{
    PackageLookup none = [](const std::string&) { return std::optional<std::string> { }; };
    EXPECT_EQ(installHint("obscure.sty", TexDistribution::TexLive, none),
        "find the package that provides it: tlmgr search --global --file /obscure.sty");
}

TEST(PackageHints, distributionPackagersGetTheirOwnCommand)
{
    EXPECT_EQ(installHint("minted.sty", TexDistribution::Fedora, kNoLookup),
        "install it: sudo dnf install 'tex(minted.sty)'");
    EXPECT_NE(installHint("minted.sty", TexDistribution::Debian, kNoLookup).find("apt"),
        std::string::npos);
    EXPECT_EQ(installHint("minted.sty", TexDistribution::MiKTeX, kNoLookup),
        "install it: miktex packages install minted");
}

TEST(PackageHints, pygmentsIsNotATexPackage)
{
    EXPECT_NE(installHint("pygmentize", TexDistribution::TexLive, kNoLookup).find("pip install pygments"),
        std::string::npos);
}

TEST(PackageHints, userInputFilesGetNoHint)
{
    // A missing \input{chapter} is the user's own file.
    std::vector<Diagnostic> diags { Diagnostic {
        .message = "File `chapter.tex' not found",
        .category = "missing-file",
        .missingFile = "chapter.tex",
    } };
    maketex::cli::addInstallHints(diags);
    EXPECT_TRUE(diags[0].hint.empty());
}

TEST(PackageHints, isInstallableCoversTexSupportFilesButNotUserSources)
{
    auto file = [](std::string name) {
        return Diagnostic { .category = "missing-file", .missingFile = std::move(name) };
    };
    EXPECT_TRUE(maketex::cli::isInstallable(file("minted.sty")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("IEEEtran.cls")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("french.ldf")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("ieee.bbx")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("ieee.cbx")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("IEEEtran.bst")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("tikzlibraryshapes.code.tex")));
    EXPECT_TRUE(maketex::cli::isInstallable(file("ecrm1000.tfm")));

    EXPECT_FALSE(maketex::cli::isInstallable(file("chapter.tex")));
    EXPECT_FALSE(maketex::cli::isInstallable(file("refs.bib")));
    EXPECT_FALSE(maketex::cli::isInstallable(file("missing-figure")));
}

TEST(PackageHints, inkscapeGetsNonTexHint)
{
    EXPECT_NE(installHint("inkscape", TexDistribution::TexLive, kNoLookup).find("Inkscape"),
        std::string::npos);
}

// As tlmgr printed it for IEEEtran.bst and array.sty: the first package
// listed holds only a copy that TeX never reads.
TEST(PackageHints, searchSkipsCopiesTexNeverReads)
{
    using maketex::cli::packageFromSearch;
    EXPECT_EQ(packageFromSearch("tlmgr: package repository https://example.org/tlnet (verified)\n"
                                "confproc:\n"
                                "\ttexmf-dist/doc/latex/confproc/example/IEEEtran.bst\n"
                                "ieeetran:\n"
                                "\ttexmf-dist/bibtex/bst/ieeetran/IEEEtran.bst\n"),
        "ieeetran");
    EXPECT_EQ(packageFromSearch("latex-tools-dev:\r\n\ttexmf-dist/tex/latex-dev/tools/array.sty\r\n"
                                "tools:\r\n\ttexmf-dist/tex/latex/tools/array.sty\r\n"),
        "tools");
    EXPECT_EQ(packageFromSearch("a:\n\ttexmf-dist/doc/latex/a/x.sty\n"), std::nullopt);
    EXPECT_EQ(packageFromSearch("tlmgr: package repository https://example.org\n"), std::nullopt);
    EXPECT_EQ(packageFromSearch("bare:\n"), "bare");
    EXPECT_EQ(packageFromSearch("bare:\nother:\n\ttexmf-dist/tex/latex/other/x.sty\n"), "bare");
}

TEST(PackageHints, withoutTexTheHintSaysHowToGetIt)
{
    auto engine = installHint("pdflatex", TexDistribution::Unknown, kNoLookup);
    EXPECT_NE(engine.find("install TeX Live"), std::string::npos) << engine;
    EXPECT_NE(engine.find("maketex doctor"), std::string::npos) << engine;
    auto custom = installHint("lualatex-dev", TexDistribution::Unknown, kNoLookup);
    EXPECT_NE(custom.find("add its folder to PATH"), std::string::npos) << custom;
}
