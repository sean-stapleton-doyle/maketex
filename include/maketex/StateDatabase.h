#pragma once

#include "maketex/Diagnostic.h"
#include "maketex/PathCodec.h"

#include <SQLiteCpp/SQLiteCpp.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace maketex {

// 32-byte BLAKE3 digest
using Hash = std::array<uint8_t, 32>;

struct FileState {
    std::string path;
    bool exists = false;
    int64_t mtime = 0;
    int64_t size = 0;
    Hash hash = { };

    static FileState absent(std::string path)
    {
        return FileState { .path = std::move(path) };
    }
};

struct RuleRecord {
    std::string name;
    std::string command;
    int64_t ran_at; // unix timestamp, 0 if never run
    bool succeeded;
};

// Compatibility and portability settings for a state database.
struct StateDbConfig {
    // Paths under this root are stored relative, so a cache restored at a
    // different checkout path still hits. Empty stores paths verbatim.
    std::filesystem::path projectRoot;

    // Build-options fingerprint (engine, tools, flags). When it differs from
    // the one stored for jobName, that job's rule records are dropped —
    // they were recorded under different build semantics. Empty skips the
    // comparison.
    std::string fingerprint;
    // The document the fingerprint belongs to. Documents sharing an output
    // directory share the database; each keeps its own fingerprint so
    // building one with different options leaves the others' state alone.
    // Empty treats the fingerprint as database-wide.
    std::string jobName;
};

// Opens the SQLite database file at path, never through a link. A link
// left at a journal's name is removed first, and so is one at the
// database's own name with SQLite::OPEN_CREATE (the name only, never what
// it leads to); without it, a database reached through a link is refused.
// SQLite is given the canonical path and, outside Windows, refuses one
// with a link anywhere in it, so none swapped in later is followed either.
// Throws SQLite::Exception as SQLite::Database does.
std::unique_ptr<SQLite::Database> openDatabaseFile(const std::filesystem::path& path, int flags);

// Whether error says the file is not a usable database (overwritten,
// truncated), rather than busy or out of reach. The state is only a cache,
// so such a file is best deleted.
bool isDamagedDatabase(const SQLite::Exception& error);

// The jobs (documents) with state in the database file at path, found
// without changing what it stores: opening a StateDatabase drops the state
// of an incompatible version. Empty for a database too old to name them.
// Throws SQLite::Exception.
std::vector<std::string> recordedJobs(const std::filesystem::path& path);

// Wraps all SQL operations against the maketex state database.
// Takes ownership of the SQLite::Database — pass an in-memory database in
// tests, a file-backed one in production.
class StateDatabase {
public:
    // Bumped when the schema or the path encoding changes incompatibly;
    // databases written by other versions are wiped on open.
    static constexpr int kSchemaVersion = 2;

    // Applies the schema to db (idempotent — uses CREATE TABLE IF NOT
    // EXISTS), then drops all stored state when the database is from an
    // incompatible schema version or carries a different fingerprint.
    explicit StateDatabase(std::unique_ptr<SQLite::Database> db,
        const StateDbConfig& config = { });

    // True when incompatible prior state was dropped during construction —
    // the whole database, or the job's rules — so the caller may want to
    // tell the user why this build runs cold.
    bool wasReset() const { return m_wasReset; }

    // File state ──────────────────────────────────────────────────────────────

    std::optional<FileState> getFileState(const std::string& path) const;
    void upsertFileState(const FileState& state);

    // Batched upsert in a single transaction — used by the loop driver to
    // persist every tracked file's state at the end of a build so the next
    // invocation's (mtime, size) fast path can skip rehashing.
    void upsertFileStates(const std::vector<FileState>& states);

    // Rule records ────────────────────────────────────────────────────────────

    std::optional<RuleRecord> getRule(const std::string& name) const;
    void upsertRule(const RuleRecord& rule);

    // Rule input snapshots ────────────────────────────────────────────────────

    std::optional<Hash> getRuleInputHash(const std::string& ruleName,
        const std::string& filePath) const;

    void setRuleInputs(const std::string& ruleName,
        const std::vector<std::pair<std::string, Hash>>& inputs);

    std::vector<std::pair<std::string, Hash>> getRuleInputs(
        const std::string& ruleName) const;

    // Records a run — the rule's outcome and the inputs it consumed — in one
    // transaction, so a crash can never pair "succeeded" with another run's
    // inputs.
    void recordRun(const RuleRecord& rule,
        const std::vector<std::pair<std::string, Hash>>& inputs);

    // What a rule's latest run reported, so a build that skips the rule can
    // report it again. The rule must be recorded; recording a new run of it
    // drops them.
    void setRuleDiagnostics(const std::string& ruleName,
        const std::vector<Diagnostic>& diagnostics);
    std::vector<Diagnostic> getRuleDiagnostics(const std::string& ruleName) const;

    // Jobs (documents) that have state here, from their fingerprints.
    std::vector<std::string> jobs() const;

    // Drops a job's rule records, fingerprint, and job-scoped metadata —
    // `clean --all` for one document in a shared output directory.
    void forgetJob(const std::string& jobName);

    // Drops only a job's rule records, so its next build runs everything.
    void forgetJobRules(const std::string& jobName);

    // Per-job metadata (e.g. an auto-detected engine remembered across runs).
    std::optional<std::string> getJobMeta(const std::string& jobName,
        const std::string& key) const;
    void setJobMeta(const std::string& jobName, const std::string& key,
        const std::string& value);

private:
    void deleteJobRules(const std::string& jobName);
    void writeRuleInputs(const std::string& ruleName,
        const std::vector<std::pair<std::string, Hash>>& inputs);
    void applySchema();
    // Starts afresh when another version's schema made the database.
    void resetForeignSchema();
    void resetIncompatibleState(const std::string& fingerprint,
        const std::string& jobName);
    std::optional<std::string> getMeta(const std::string& key) const;
    void setMeta(const std::string& key, const std::string& value);

    std::unique_ptr<SQLite::Database> m_db;
    PathCodec m_codec;
    bool m_wasReset = false;
};

} // namespace maketex
