#include "maketex/StateDatabase.h"

#include <sqlite3.h>

#include <cstring>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace maketex {

namespace {

    constexpr auto k_schema = R"sql(
    CREATE TABLE IF NOT EXISTS file_states (
        path       TEXT    PRIMARY KEY NOT NULL,
        is_present INTEGER NOT NULL DEFAULT 1,
        mtime      INTEGER NOT NULL DEFAULT 0,
        size       INTEGER NOT NULL DEFAULT 0,
        hash       BLOB    NOT NULL
    );

    CREATE TABLE IF NOT EXISTS rules (
        name      TEXT    PRIMARY KEY,
        command   TEXT    NOT NULL,
        ran_at    INTEGER NOT NULL DEFAULT 0,
        succeeded INTEGER NOT NULL DEFAULT 0
    );

    CREATE TABLE IF NOT EXISTS rule_inputs (
        rule_name   TEXT NOT NULL REFERENCES rules(name) ON DELETE CASCADE,
        file_path   TEXT NOT NULL,
        hash_at_run BLOB NOT NULL,
        PRIMARY KEY (rule_name, file_path)
    );

    CREATE TABLE IF NOT EXISTS rule_diagnostics (
        rule_name    TEXT    NOT NULL REFERENCES rules(name) ON DELETE CASCADE,
        position     INTEGER NOT NULL,
        severity     INTEGER NOT NULL,
        file         TEXT    NOT NULL,
        source_path  TEXT    NOT NULL,
        line         INTEGER NOT NULL,
        message      TEXT    NOT NULL,
        category     TEXT    NOT NULL,
        raw_context  TEXT    NOT NULL,
        missing_file TEXT    NOT NULL,
        hint         TEXT    NOT NULL,
        PRIMARY KEY (rule_name, position)
    );

    CREATE TABLE IF NOT EXISTS meta (
        key   TEXT PRIMARY KEY NOT NULL,
        value TEXT NOT NULL
    );
)sql";

    Hash columnToHash(const SQLite::Column& col)
    {
        if (col.getBytes() != static_cast<int>(sizeof(Hash)))
            throw std::runtime_error("Corrupt hash blob: unexpected size");
        Hash h;
        std::memcpy(h.data(), col.getBlob(), sizeof(Hash));
        return h;
    }

    // How long to wait for another maketex to finish writing.
    constexpr int kBusyTimeoutMs = 10'000;

    std::vector<std::string> fingerprintedJobs(const SQLite::Database& db)
    {
        constexpr std::string_view kPrefix = "fingerprint:";
        std::vector<std::string> jobs;
        SQLite::Statement q(db, "SELECT key FROM meta WHERE key LIKE 'fingerprint:%'");
        while (q.executeStep())
            jobs.push_back(q.getColumn(0).getString().substr(kPrefix.size()));
        return jobs;
    }

} // namespace

bool isDamagedDatabase(const SQLite::Exception& error)
{
    return error.getErrorCode() == SQLITE_NOTADB || error.getErrorCode() == SQLITE_CORRUPT;
}

std::vector<std::string> recordedJobs(const fs::path& path)
{
    // Read-write, though nothing is written: a read-only connection leaves
    // the journal files it had to create behind.
    auto db = openDatabaseFile(path, SQLite::OPEN_READWRITE);
    db->setBusyTimeout(kBusyTimeoutMs);
    if (!db->tableExists("meta"))
        return { };
    return fingerprintedJobs(*db);
}

std::unique_ptr<SQLite::Database> openDatabaseFile(const fs::path& path, int flags)
{
    std::error_code ec;
    auto dir = fs::weakly_canonical(path.parent_path(), ec);
    fs::path file = (ec ? path.parent_path() : dir) / path.filename();
    // A link at a journal's name is removed: on Windows SQLite would write
    // the journal through it.
    for (const char* suffix : { "-journal", "-wal", "-shm" }) {
        fs::path name = file;
        name += suffix;
        if (fs::is_symlink(fs::symlink_status(name, ec)))
            fs::remove(name, ec);
    }
    // A link at the database's own name is replaced when creating it, and
    // otherwise refused: by OPEN_NOFOLLOW, which SQLite's Windows VFS
    // does not implement, so there it is refused here.
    if (fs::is_symlink(fs::symlink_status(file, ec))) {
        if ((flags & SQLite::OPEN_CREATE) != 0)
            fs::remove(file, ec);
#ifdef _WIN32
        else
            throw SQLite::Exception("cannot open " + file.string() + ": it is a link");
#endif
    }
    return std::make_unique<SQLite::Database>(file.string(), flags | SQLite::OPEN_NOFOLLOW);
}

StateDatabase::StateDatabase(std::unique_ptr<SQLite::Database> db,
    const StateDbConfig& config)
    : m_db(std::move(db))
    , m_codec(config.projectRoot)
{
    // Two maketex processes on one output directory (a watch session and a
    // manual build) take turns instead of failing with SQLITE_BUSY.
    m_db->setBusyTimeout(kBusyTimeoutMs);
    m_db->exec("PRAGMA journal_mode=WAL");
    // Off until the schema is known to be this version's, so that another's
    // tables can be dropped in any order.
    m_db->exec("PRAGMA foreign_keys=OFF");
    applySchema();
    resetForeignSchema();
    m_db->exec("PRAGMA foreign_keys=ON");
    resetIncompatibleState(config.fingerprint, config.jobName);
}

void StateDatabase::applySchema()
{
    m_db->exec(k_schema);
}

void StateDatabase::resetForeignSchema()
{
    // Every version keeps its number in this table, so its own columns
    // must never change.
    auto storedVersion = getMeta("schema_version");
    if (storedVersion == std::to_string(kSchemaVersion))
        return;
    bool holdsState = storedVersion.has_value();
    if (!holdsState) {
        // No manifest: either a brand-new database or one written before
        // the meta table existed (schema v1, absolute paths).
        SQLite::Statement q(*m_db,
            "SELECT EXISTS (SELECT 1 FROM file_states)"
            " OR EXISTS (SELECT 1 FROM rules)");
        holdsState = q.executeStep() && q.getColumn(0).getInt() != 0;
    }
    if (!holdsState)
        return;

    // Never try to migrate: wrong state silently corrupts incremental
    // decisions, while an empty database merely costs one full build. The
    // tables themselves go, not only their rows: another version's may have
    // other columns, and CREATE TABLE IF NOT EXISTS would keep those.
    std::vector<std::string> tables;
    {
        SQLite::Statement q(*m_db,
            "SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT GLOB 'sqlite_*'");
        while (q.executeStep())
            tables.push_back(q.getColumn(0).getString());
    }
    SQLite::Transaction tx(*m_db);
    for (const auto& table : tables)
        m_db->exec("DROP TABLE IF EXISTS \"" + table + "\"");
    applySchema();
    tx.commit();
    m_wasReset = true;
}

// ── Manifest ──────────────────────────────────────────────────────────────────

std::optional<std::string> StateDatabase::getMeta(const std::string& key) const
{
    SQLite::Statement q(*m_db, "SELECT value FROM meta WHERE key = ?");
    q.bind(1, key);
    if (!q.executeStep())
        return std::nullopt;
    return q.getColumn(0).getString();
}

void StateDatabase::setMeta(const std::string& key, const std::string& value)
{
    SQLite::Statement s(*m_db,
        "INSERT OR REPLACE INTO meta (key, value) VALUES (?, ?)");
    s.bind(1, key);
    s.bind(2, value);
    s.exec();
}

void StateDatabase::resetIncompatibleState(const std::string& fingerprint,
    const std::string& jobName)
{
    const std::string fingerprintKey = jobName.empty() ? "fingerprint" : "fingerprint:" + jobName;
    auto storedFingerprint = getMeta(fingerprintKey);

    bool fingerprintChanged = !fingerprint.empty() && storedFingerprint.has_value()
        && *storedFingerprint != fingerprint;

    SQLite::Transaction tx(*m_db);
    if (fingerprintChanged) {
        // Only this job's rules: every rule name ends in ":<job>", plus a
        // "#…" suffix for derived records. file_states is a pure content
        // cache and stays valid.
        if (jobName.empty()) {
            m_db->exec("DELETE FROM rule_inputs; DELETE FROM rules;");
        } else {
            deleteJobRules(jobName);
        }
        m_wasReset = true;
    }
    setMeta("schema_version", std::to_string(kSchemaVersion));
    if (!fingerprint.empty() || !storedFingerprint.has_value())
        setMeta(fingerprintKey, fingerprint);
#ifdef MAKETEX_VERSION
    setMeta("maketex_version", MAKETEX_VERSION); // informational only
#endif
    tx.commit();
}

void StateDatabase::deleteJobRules(const std::string& jobName)
{
    // Every rule name ends in ":<job>", plus a "#…" suffix for derived
    // records.
    std::vector<std::string> doomed;
    SQLite::Statement q(*m_db, "SELECT name FROM rules");
    const std::string suffix = ":" + jobName;
    while (q.executeStep()) {
        std::string name = q.getColumn(0).getString();
        std::string_view base = name;
        base = base.substr(0, base.find('#'));
        if (base.ends_with(suffix))
            doomed.push_back(std::move(name));
    }
    SQLite::Statement del(*m_db, "DELETE FROM rules WHERE name = ?");
    for (const auto& name : doomed) {
        del.bind(1, name);
        del.exec();
        del.reset();
    }
}

std::vector<std::string> StateDatabase::jobs() const
{
    return fingerprintedJobs(*m_db);
}

void StateDatabase::forgetJob(const std::string& jobName)
{
    SQLite::Transaction tx(*m_db);
    deleteJobRules(jobName);
    // Not LIKE, which ignores case and takes the _ in a job's name for any
    // character. A key has no colon of its own: one after the prefix belongs
    // to a job whose name starts with this one and a colon.
    SQLite::Statement del(*m_db,
        "DELETE FROM meta WHERE key = ?1 OR"
        " (substr(key, 1, length(?2)) = ?2 AND instr(substr(key, length(?2) + 1), ':') = 0)");
    del.bind(1, "fingerprint:" + jobName);
    del.bind(2, "job:" + jobName + ":");
    del.exec();
    tx.commit();
}

void StateDatabase::forgetJobRules(const std::string& jobName)
{
    SQLite::Transaction tx(*m_db);
    deleteJobRules(jobName);
    tx.commit();
}

std::optional<std::string> StateDatabase::getJobMeta(const std::string& jobName,
    const std::string& key) const
{
    return getMeta("job:" + jobName + ":" + key);
}

void StateDatabase::setJobMeta(const std::string& jobName,
    const std::string& key, const std::string& value)
{
    setMeta("job:" + jobName + ":" + key, value);
}

// ── File state ────────────────────────────────────────────────────────────────

std::optional<FileState> StateDatabase::getFileState(const std::string& path) const
{
    SQLite::Statement q(*m_db,
        "SELECT is_present, mtime, size, hash FROM file_states WHERE path = ?");
    q.bind(1, m_codec.encode(path));
    if (!q.executeStep())
        return std::nullopt;

    // Callers think in absolute paths; the encoded form is storage-only.
    if (q.getColumn(0).getInt() == 0)
        return FileState::absent(path);

    return FileState {
        .path = path,
        .exists = true,
        .mtime = q.getColumn(1).getInt64(),
        .size = q.getColumn(2).getInt64(),
        .hash = columnToHash(q.getColumn(3)),
    };
}

void StateDatabase::upsertFileState(const FileState& state)
{
    SQLite::Statement s(*m_db,
        "INSERT OR REPLACE INTO file_states (path, is_present, mtime, size, hash)"
        " VALUES (?, ?, ?, ?, ?)");
    s.bind(1, m_codec.encode(state.path));
    s.bind(2, static_cast<int>(state.exists));
    s.bind(3, state.mtime);
    s.bind(4, state.size);
    s.bind(5, state.hash.data(), static_cast<int>(state.hash.size()));
    s.exec();
}

void StateDatabase::upsertFileStates(const std::vector<FileState>& states)
{
    SQLite::Transaction tx(*m_db);
    for (const auto& state : states)
        upsertFileState(state);
    tx.commit();
}

// ── Rule records ──────────────────────────────────────────────────────────────

std::optional<RuleRecord> StateDatabase::getRule(const std::string& name) const
{
    SQLite::Statement q(*m_db,
        "SELECT name, command, ran_at, succeeded FROM rules WHERE name = ?");
    q.bind(1, name);
    if (!q.executeStep())
        return std::nullopt;

    return RuleRecord {
        .name = q.getColumn(0).getString(),
        .command = q.getColumn(1).getString(),
        .ran_at = q.getColumn(2).getInt64(),
        .succeeded = q.getColumn(3).getInt() != 0,
    };
}

void StateDatabase::upsertRule(const RuleRecord& rule)
{
    SQLite::Statement s(*m_db,
        "INSERT OR REPLACE INTO rules (name, command, ran_at, succeeded)"
        " VALUES (?, ?, ?, ?)");
    s.bind(1, rule.name);
    s.bind(2, rule.command);
    s.bind(3, rule.ran_at);
    s.bind(4, static_cast<int>(rule.succeeded));
    s.exec();
}

// ── Rule input snapshots ──────────────────────────────────────────────────────

std::optional<Hash> StateDatabase::getRuleInputHash(const std::string& ruleName,
    const std::string& filePath) const
{
    SQLite::Statement q(*m_db,
        "SELECT hash_at_run FROM rule_inputs"
        " WHERE rule_name = ? AND file_path = ?");
    q.bind(1, ruleName);
    q.bind(2, m_codec.encode(filePath));
    if (!q.executeStep())
        return std::nullopt;

    return columnToHash(q.getColumn(0));
}

void StateDatabase::setRuleInputs(const std::string& ruleName,
    const std::vector<std::pair<std::string, Hash>>& inputs)
{
    SQLite::Transaction tx(*m_db);
    writeRuleInputs(ruleName, inputs);
    tx.commit();
}

void StateDatabase::recordRun(const RuleRecord& rule,
    const std::vector<std::pair<std::string, Hash>>& inputs)
{
    SQLite::Transaction tx(*m_db);
    // rules must exist before rule_inputs can reference it (FK constraint).
    upsertRule(rule);
    writeRuleInputs(rule.name, inputs);
    tx.commit();
}

void StateDatabase::writeRuleInputs(const std::string& ruleName,
    const std::vector<std::pair<std::string, Hash>>& inputs)
{
    SQLite::Statement del(*m_db,
        "DELETE FROM rule_inputs WHERE rule_name = ?");
    del.bind(1, ruleName);
    del.exec();

    SQLite::Statement ins(*m_db,
        "INSERT INTO rule_inputs (rule_name, file_path, hash_at_run)"
        " VALUES (?, ?, ?)");
    for (const auto& [path, hash] : inputs) {
        ins.bind(1, ruleName);
        ins.bind(2, m_codec.encode(path));
        ins.bind(3, hash.data(), static_cast<int>(hash.size()));
        ins.exec();
        ins.reset();
    }
}

std::vector<std::pair<std::string, Hash>> StateDatabase::getRuleInputs(
    const std::string& ruleName) const
{
    SQLite::Statement q(*m_db,
        "SELECT file_path, hash_at_run FROM rule_inputs WHERE rule_name = ?");
    q.bind(1, ruleName);

    std::vector<std::pair<std::string, Hash>> result;
    while (q.executeStep())
        result.emplace_back(m_codec.decode(q.getColumn(0).getString()).string(),
            columnToHash(q.getColumn(1)));

    return result;
}

// ── Rule diagnostics ──────────────────────────────────────────────────────────

void StateDatabase::setRuleDiagnostics(const std::string& ruleName,
    const std::vector<Diagnostic>& diagnostics)
{
    SQLite::Transaction tx(*m_db);
    SQLite::Statement del(*m_db, "DELETE FROM rule_diagnostics WHERE rule_name = ?");
    del.bind(1, ruleName);
    del.exec();

    SQLite::Statement ins(*m_db,
        "INSERT INTO rule_diagnostics (rule_name, position, severity, file, source_path,"
        " line, message, category, raw_context, missing_file, hint)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    int position = 0;
    for (const auto& d : diagnostics) {
        ins.bind(1, ruleName);
        ins.bind(2, position++);
        ins.bind(3, static_cast<int>(d.severity));
        ins.bind(4, d.file);
        ins.bind(5, d.sourcePath.empty() ? std::string { } : m_codec.encode(d.sourcePath));
        ins.bind(6, d.line);
        ins.bind(7, d.message);
        ins.bind(8, d.category);
        ins.bind(9, d.rawContext);
        ins.bind(10, d.missingFile);
        ins.bind(11, d.hint);
        ins.exec();
        ins.reset();
    }
    tx.commit();
}

std::vector<Diagnostic> StateDatabase::getRuleDiagnostics(const std::string& ruleName) const
{
    SQLite::Statement q(*m_db,
        "SELECT severity, file, source_path, line, message, category, raw_context,"
        " missing_file, hint FROM rule_diagnostics WHERE rule_name = ? ORDER BY position");
    q.bind(1, ruleName);

    std::vector<Diagnostic> result;
    while (q.executeStep()) {
        const auto sourcePath = q.getColumn(2).getString();
        result.push_back(Diagnostic {
            .severity = static_cast<Diagnostic::Severity>(q.getColumn(0).getInt()),
            .file = q.getColumn(1).getString(),
            .sourcePath = sourcePath.empty() ? fs::path { } : fs::path(m_codec.decode(sourcePath)),
            .line = q.getColumn(3).getInt(),
            .message = q.getColumn(4).getString(),
            .category = q.getColumn(5).getString(),
            .rawContext = q.getColumn(6).getString(),
            .missingFile = q.getColumn(7).getString(),
            .hint = q.getColumn(8).getString(),
        });
    }
    return result;
}

} // namespace maketex
