#include "maketex/StateDatabase.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace maketex;

namespace {

std::unique_ptr<SQLite::Database> makeMemoryDb()
{
    return std::make_unique<SQLite::Database>(
        ":memory:", SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
}

Hash makeHash(uint8_t fill)
{
    Hash h;
    h.fill(fill);
    return h;
}

} // namespace

// ── File state ────────────────────────────────────────────────────────────────

TEST(StateDatabase, getFileState_missingReturnsNullopt)
{
    StateDatabase db(makeMemoryDb());
    EXPECT_EQ(db.getFileState("/no/such/file"), std::nullopt);
}

TEST(StateDatabase, upsertAndGetFileState)
{
    StateDatabase db(makeMemoryDb());
    FileState fs { .path = "/a/b.tex", .exists = true, .mtime = 1000, .size = 512, .hash = makeHash(0xAB) };
    db.upsertFileState(fs);

    auto result = db.getFileState("/a/b.tex");
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->path, "/a/b.tex");
    EXPECT_TRUE(result->exists);
    EXPECT_EQ(result->mtime, 1000);
    EXPECT_EQ(result->size, 512);
    EXPECT_EQ(result->hash, makeHash(0xAB));
}

TEST(StateDatabase, upsertFileState_overwritesExisting)
{
    StateDatabase db(makeMemoryDb());
    FileState fs { .path = "/a/b.tex", .exists = true, .mtime = 1000, .size = 512, .hash = makeHash(0x01) };
    db.upsertFileState(fs);

    fs.mtime = 2000;
    fs.hash = makeHash(0x02);
    db.upsertFileState(fs);

    auto result = db.getFileState("/a/b.tex");
    ASSERT_TRUE(result.has_value());
    EXPECT_TRUE(result->exists);
    EXPECT_EQ(result->mtime, 2000);
    EXPECT_EQ(result->hash, makeHash(0x02));
}

TEST(StateDatabase, upsertAndGetAbsentFileState)
{
    StateDatabase db(makeMemoryDb());
    db.upsertFileState(FileState::absent("/a/missing.aux"));

    auto result = db.getFileState("/a/missing.aux");
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->path, "/a/missing.aux");
    EXPECT_FALSE(result->exists);
}

TEST(StateDatabase, absentOverwritesPresent)
{
    StateDatabase db(makeMemoryDb());
    FileState present { .path = "/a/b.aux", .exists = true, .mtime = 1, .size = 1, .hash = makeHash(0x01) };
    db.upsertFileState(present);
    db.upsertFileState(FileState::absent("/a/b.aux"));

    auto result = db.getFileState("/a/b.aux");
    ASSERT_TRUE(result.has_value());
    EXPECT_FALSE(result->exists);
}

// ── Rule records ──────────────────────────────────────────────────────────────

TEST(StateDatabase, getRule_missingReturnsNullopt)
{
    StateDatabase db(makeMemoryDb());
    EXPECT_EQ(db.getRule("latex"), std::nullopt);
}

TEST(StateDatabase, upsertAndGetRule)
{
    StateDatabase db(makeMemoryDb());
    RuleRecord rule { .name = "latex", .command = "pdflatex -recorder", .ran_at = 999, .succeeded = true };
    db.upsertRule(rule);

    auto result = db.getRule("latex");
    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(result->name, "latex");
    EXPECT_EQ(result->command, "pdflatex -recorder");
    EXPECT_EQ(result->ran_at, 999);
    EXPECT_TRUE(result->succeeded);
}

// ── Rule input snapshots ──────────────────────────────────────────────────────

TEST(StateDatabase, getRuleInputHash_missingReturnsNullopt)
{
    StateDatabase db(makeMemoryDb());
    EXPECT_EQ(db.getRuleInputHash("latex", "/a/b.tex"), std::nullopt);
}

TEST(StateDatabase, setAndGetRuleInputs)
{
    StateDatabase db(makeMemoryDb());
    db.upsertRule({ .name = "latex", .command = "pdflatex", .ran_at = 0, .succeeded = false });

    std::vector<std::pair<std::string, Hash>> inputs {
        { "/a/main.tex", makeHash(0x01) },
        { "/a/chapter.tex", makeHash(0x02) },
    };
    db.setRuleInputs("latex", inputs);

    auto stored = db.getRuleInputs("latex");
    ASSERT_EQ(stored.size(), 2u);

    EXPECT_EQ(db.getRuleInputHash("latex", "/a/main.tex"), makeHash(0x01));
    EXPECT_EQ(db.getRuleInputHash("latex", "/a/chapter.tex"), makeHash(0x02));
}

TEST(StateDatabase, setRuleInputs_replacesExisting)
{
    StateDatabase db(makeMemoryDb());
    db.upsertRule({ .name = "latex", .command = "pdflatex", .ran_at = 0, .succeeded = false });

    db.setRuleInputs("latex", { { "/a/main.tex", makeHash(0x01) } });
    db.setRuleInputs("latex", { { "/a/other.tex", makeHash(0x02) } });

    auto stored = db.getRuleInputs("latex");
    ASSERT_EQ(stored.size(), 1u);
    EXPECT_EQ(stored[0].first, "/a/other.tex");
    EXPECT_EQ(db.getRuleInputHash("latex", "/a/main.tex"), std::nullopt);
}

// ── manifest / compatibility ──────────────────────────────────────────────────

TEST(StateDatabase, freshDatabaseIsNotReset)
{
    StateDatabase db(makeMemoryDb(),
        { .projectRoot = "/proj", .fingerprint = "engine=pdflatex" });
    EXPECT_FALSE(db.wasReset());
}

TEST(StateDatabase, matchingFingerprintKeepsState)
{
    maketex::test_utils::ScopedTempDir tmp("maketex_statedb_keep");
    const auto& dir = tmp.path();
    auto path = (dir / "state.db").string();
    maketex::StateDbConfig config { .fingerprint = "fp-a" };
    {
        StateDatabase db(std::make_unique<SQLite::Database>(path,
                             SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
            config);
        db.upsertRule({ .name = "r", .command = "c", .ran_at = 1, .succeeded = true });
    }
    StateDatabase db(std::make_unique<SQLite::Database>(path,
                         SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
        config);
    EXPECT_FALSE(db.wasReset());
    EXPECT_TRUE(db.getRule("r").has_value());
}

TEST(StateDatabase, changedFingerprintWipesState)
{
    // A file-backed db in a temp dir so two StateDatabase instances can
    // open the same store in sequence.
    maketex::test_utils::ScopedTempDir tmp("maketex_statedb_fp");
    const auto& dir = tmp.path();
    auto path = (dir / "state.db").string();
    {
        StateDatabase db(std::make_unique<SQLite::Database>(path,
                             SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
            { .fingerprint = "fp-a" });
        db.upsertRule({ .name = "r", .command = "c", .ran_at = 1, .succeeded = true });
    }
    StateDatabase db(std::make_unique<SQLite::Database>(path,
                         SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
        { .fingerprint = "fp-b" });
    EXPECT_TRUE(db.wasReset());
    EXPECT_FALSE(db.getRule("r").has_value());
}

TEST(StateDatabase, schemaV1DatabaseIsWiped)
{
    // Simulate a pre-manifest database: tables with rows but no meta table.
    auto raw = makeMemoryDb();
    raw->exec("CREATE TABLE rules (name TEXT PRIMARY KEY, command TEXT NOT NULL,"
              " ran_at INTEGER NOT NULL DEFAULT 0,"
              " succeeded INTEGER NOT NULL DEFAULT 0);"
              "INSERT INTO rules VALUES ('old', 'cmd', 1, 1);");

    StateDatabase db(std::move(raw));
    EXPECT_TRUE(db.wasReset());
    EXPECT_FALSE(db.getRule("old").has_value());
}

// ── path portability ──────────────────────────────────────────────────────────

TEST(StateDatabase, projectRootMakesFileStatePortable)
{
    maketex::test_utils::ScopedTempDir tmp("maketex_statedb_portable");
    const auto& dir = tmp.path();
    auto path = (dir / "state.db").string();
    {
        StateDatabase db(std::make_unique<SQLite::Database>(path,
                             SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
            { .projectRoot = "/checkout/a" });
        db.upsertFileState(FileState {
            .path = "/checkout/a/main.tex", .exists = true, .mtime = 7, .size = 3 });
    }
    // Same store, different absolute location: the relative key must hit.
    StateDatabase db(std::make_unique<SQLite::Database>(path,
                         SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE),
        { .projectRoot = "/checkout/b" });
    auto state = db.getFileState("/checkout/b/main.tex");
    ASSERT_TRUE(state.has_value());
    EXPECT_EQ(state->mtime, 7);
    EXPECT_EQ(state->path, "/checkout/b/main.tex");
}

TEST(StateDatabase, ruleInputsDecodeAgainstCurrentRoot)
{
    using maketex::test_utils::absolutePath;
    const std::string mainTex = absolutePath("/proj/main.tex");
    const std::string articleCls = absolutePath("/usr/texmf/article.cls");
    StateDatabase db(makeMemoryDb(), { .projectRoot = absolutePath("/proj") });
    db.upsertRule({ .name = "latex", .command = "c", .ran_at = 1, .succeeded = true });
    db.setRuleInputs("latex", { { mainTex, Hash { 1 } }, { articleCls, Hash { 2 } } });

    EXPECT_TRUE(db.getRuleInputHash("latex", mainTex).has_value());

    // Compared as paths: Windows hands them back with its own separator.
    auto inputs = db.getRuleInputs("latex");
    ASSERT_EQ(inputs.size(), 2u);
    std::vector<std::filesystem::path> paths { inputs[0].first, inputs[1].first };
    EXPECT_NE(std::find(paths.begin(), paths.end(), std::filesystem::path(mainTex)), paths.end());
    EXPECT_NE(std::find(paths.begin(), paths.end(), std::filesystem::path(articleCls)), paths.end());
}

TEST(StateDatabaseTest, jobMetaIsScopedPerJobAndClearedByForgetJob)
{
    auto raw = std::make_unique<SQLite::Database>(":memory:",
        SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    StateDatabase db(std::move(raw));

    EXPECT_FALSE(db.getJobMeta("paper", "detected_engine").has_value());
    db.setJobMeta("paper", "detected_engine", "lualatex");
    db.setJobMeta("slides", "detected_engine", "xelatex");

    EXPECT_EQ(db.getJobMeta("paper", "detected_engine"), "lualatex");
    EXPECT_EQ(db.getJobMeta("slides", "detected_engine"), "xelatex");

    db.forgetJobRules("paper");
    EXPECT_EQ(db.getJobMeta("paper", "detected_engine"), "lualatex");

    db.forgetJob("paper");
    EXPECT_FALSE(db.getJobMeta("paper", "detected_engine").has_value());
    EXPECT_EQ(db.getJobMeta("slides", "detected_engine"), "xelatex");
}

class StateDatabaseFileTest : public maketex::test_utils::TempDirFixture {
protected:
    const char* dirName() const override { return "maketex_statedb_file_test"; }
};

TEST_F(StateDatabaseFileTest, recordedJobsLeavesAnOlderVersionsStateAlone)
{
    const auto path = m_dir / "state.db";
    {
        SQLite::Database db(path.string(), SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT);"
                "INSERT INTO meta VALUES ('schema_version', '1'), ('fingerprint:a', 'x'), ('fingerprint:b', 'y');");
    }
    EXPECT_EQ(maketex::recordedJobs(path), (std::vector<std::string> { "a", "b" }));

    SQLite::Database db(path.string());
    EXPECT_EQ(db.execAndGet("SELECT count(*) FROM meta").getInt(), 3);
    EXPECT_FALSE(db.tableExists("rules"));
}

TEST_F(StateDatabaseFileTest, damagedIsToldFromMissing)
{
    auto damaged = [](const std::filesystem::path& path) {
        try {
            maketex::recordedJobs(path);
        } catch (const SQLite::Exception& e) {
            return maketex::isDamagedDatabase(e);
        }
        ADD_FAILURE() << "read " << path;
        return false;
    };
    EXPECT_TRUE(damaged(writeFile("garbage.db", std::string(200, 'g'))));
    EXPECT_FALSE(damaged(m_dir / "none.db"));
}

TEST(StateDatabaseTest, ruleDiagnosticsLastUntilTheRuleRunsAgain)
{
    StateDatabase db(maketex::test_utils::makeMemoryDb(), { .projectRoot = "/project" });
    const maketex::RuleRecord rule { .name = "bibtex:main", .command = "bibtex", .ran_at = 1, .succeeded = true };
    db.recordRun(rule, { });
    db.setRuleDiagnostics("bibtex:main", { {
                                               .severity = maketex::Diagnostic::Severity::Warning,
                                               .file = "refs.bib",
                                               .sourcePath = "/project/refs.bib",
                                               .line = 4,
                                               .message = "empty year in 'k'",
                                               .category = "bibtex",
                                               .rawContext = "context",
                                               .missingFile = "x.sty",
                                               .hint = "add one",
                                           },
                                             { .message = "second" } });

    auto stored = db.getRuleDiagnostics("bibtex:main");
    ASSERT_EQ(stored.size(), 2U);
    EXPECT_EQ(stored[0].severity, maketex::Diagnostic::Severity::Warning);
    EXPECT_EQ(stored[0].file, "refs.bib");
    EXPECT_EQ(stored[0].sourcePath, std::filesystem::path("/project/refs.bib"));
    EXPECT_EQ(stored[0].line, 4);
    EXPECT_EQ(stored[0].message, "empty year in 'k'");
    EXPECT_EQ(stored[0].category, "bibtex");
    EXPECT_EQ(stored[0].rawContext, "context");
    EXPECT_EQ(stored[0].missingFile, "x.sty");
    EXPECT_EQ(stored[0].hint, "add one");
    EXPECT_EQ(stored[1].message, "second");
    EXPECT_TRUE(stored[1].sourcePath.empty());

    db.recordRun(rule, { });
    EXPECT_TRUE(db.getRuleDiagnostics("bibtex:main").empty());
}

TEST(StateDatabase, anotherVersionsTablesAreReplaced)
{
    // The same table names with other columns, a table this version lacks,
    // and a row that references another.
    auto raw = makeMemoryDb();
    raw->exec("CREATE TABLE meta (key TEXT PRIMARY KEY NOT NULL, value TEXT NOT NULL);"
              "INSERT INTO meta VALUES ('schema_version', '99'), ('job:main:x', 'old');"
              "CREATE TABLE rules (id INTEGER PRIMARY KEY, label TEXT);"
              "INSERT INTO rules VALUES (1, 'old');"
              "CREATE TABLE later (rule INTEGER REFERENCES rules(id));"
              "INSERT INTO later VALUES (1);"
              "CREATE TABLE file_states (location TEXT);");

    StateDatabase db(std::move(raw), { .fingerprint = "f", .jobName = "main" });
    EXPECT_TRUE(db.wasReset());
    EXPECT_FALSE(db.getJobMeta("main", "x").has_value());
    db.upsertRule({ .name = "latex:main", .command = "main.tex", .succeeded = true });
    EXPECT_TRUE(db.getRule("latex:main").has_value());
    db.upsertFileState(maketex::FileState::absent("/a.tex"));
    EXPECT_TRUE(db.getFileState("/a.tex").has_value());
}

TEST(StateDatabase, forgettingAJobKeepsThoseWithSimilarNames)
{
    StateDatabase db(makeMemoryDb());
    for (const char* job : { "my_paper", "my-paper", "MY_PAPER", "my_paper:2" })
        db.setJobMeta(job, "key", job);

    db.forgetJob("my_paper");
    EXPECT_FALSE(db.getJobMeta("my_paper", "key").has_value());
    for (const char* job : { "my-paper", "MY_PAPER", "my_paper:2" })
        EXPECT_EQ(db.getJobMeta(job, "key"), job);
}
