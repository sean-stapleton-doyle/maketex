#include "maketex/parsers/IndexDeclarations.h"

#include <gtest/gtest.h>

using maketex::IndexDeclaration;
using maketex::parseIndexDeclarations;

using Strings = std::vector<std::string>;

TEST(IndexDeclarations, readsAnImakeidxIndexWithItsOptions)
{
    auto decls = parseIndexDeclarations(
        "\\makeindex[name=people, title={People, places}, options={-c -s people.ist}]", "main");

    ASSERT_EQ(decls.size(), 1u);
    EXPECT_EQ(decls[0].input, "people.idx");
    EXPECT_EQ(decls[0].output, "people.ind");
    EXPECT_EQ(decls[0].flags, (Strings { "-c" }));
    EXPECT_EQ(decls[0].style, "people.ist");
}

TEST(IndexDeclarations, anIndexWithoutANameIsTheJobs)
{
    auto decls = parseIndexDeclarations(
        "\\makeindex[options=-s main.ist]\n\\makeindex[name=\\jobname-aut]", "thesis");

    ASSERT_EQ(decls.size(), 2u);
    EXPECT_EQ(decls[0].input, "thesis.idx");
    EXPECT_EQ(decls[0].style, "main.ist");
    EXPECT_EQ(decls[1].input, "thesis-aut.idx");
}

TEST(IndexDeclarations, dropsOptionsThatNameFilesToWrite)
{
    auto decls = parseIndexDeclarations(
        "\\makeindex[name=a,options=-o ../../evil -t /tmp/log -gl -p 7 -s \"my style.ist\" -z stray]", "main");

    ASSERT_EQ(decls.size(), 1u);
    EXPECT_EQ(decls[0].flags, (Strings { "-gl", "-p", "7" }));
    EXPECT_EQ(decls[0].style, "my style.ist");
    EXPECT_EQ(decls[0].output, "a.ind");
}

TEST(IndexDeclarations, readsTheIndexPackagesOwnExtensions)
{
    auto decls = parseIndexDeclarations(
        "\\newindex{aut}{adx}{and} {Name \\emph{Index}}\n\\newindexstyle{x}{y}{z}", "main");

    ASSERT_EQ(decls.size(), 1u);
    EXPECT_EQ(decls[0].input, "main.adx");
    EXPECT_EQ(decls[0].output, "main.and");
}

TEST(IndexDeclarations, ignoresPlainAndUnfinishedDeclarations)
{
    EXPECT_TRUE(parseIndexDeclarations("\\makeindex \\begin{document}[x]", "main").empty());
    EXPECT_TRUE(parseIndexDeclarations("\\makeindex[name=people", "main").empty());
    // splitidx: \newindex[Title]{tag} names no files.
    EXPECT_TRUE(parseIndexDeclarations("\\newindex[People]{ppl}", "main").empty());
    EXPECT_TRUE(parseIndexDeclarations("\\newindex{a}{b}", "main").empty());
}
