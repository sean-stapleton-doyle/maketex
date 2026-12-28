#include "Config.h"

#include "Platform.h"
#include "Suggest.h"

#include "maketex/diagnostics/Categories.h"
#include "maketex/tools/ToolRecipe.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <fstream>
#include <limits>
#include <regex>
#include <span>
#include <sstream>
#include <utility>

namespace fs = std::filesystem;

namespace maketex::cli {

std::optional<fs::path> findConfigFile(const fs::path& startDir)
{
    std::error_code ec;
    fs::path dir = fs::absolute(startDir, ec);
    if (ec)
        return std::nullopt;

    // The search is scoped to the project: it stops at the repository root
    // (a directory holding .git, .hg, or .svn) and never reaches the home
    // directory, so a stray ~/maketex.toml with `main` set cannot hijack
    // builds of unrelated documents.
    fs::path home = homeDirectory();
    if (!home.empty())
        home = fs::weakly_canonical(home, ec);
    while (true) {
        if (!home.empty() && fs::weakly_canonical(dir, ec) == home)
            return std::nullopt;
        fs::path candidate = dir / "maketex.toml";
        if (fs::is_regular_file(candidate, ec))
            return candidate;
        for (const char* vcs : { ".git", ".hg", ".svn" })
            if (fs::exists(dir / vcs, ec))
                return std::nullopt;
        fs::path parent = dir.parent_path();
        if (parent == dir)
            return std::nullopt;
        dir = std::move(parent);
    }
}

namespace {

    // Accumulates user-facing "file:line: message" strings.
    class Errors {
    public:
        explicit Errors(const fs::path& sourceFile)
            : m_sourceFile(sourceFile)
        {
        }

        void add(const toml::node& node, std::string_view message)
        {
            m_messages.push_back(std::format("{}:{}: {}",
                m_sourceFile.string(), node.source().begin.line, message));
        }

        bool empty() const { return m_messages.empty(); }

        std::string join() const
        {
            std::string joined;
            for (const auto& m : m_messages) {
                if (!joined.empty())
                    joined += '\n';
                joined += m;
            }
            return joined;
        }

    private:
        const fs::path& m_sourceFile;
        std::vector<std::string> m_messages;
    };

    // The key as messages name it: with its table ("watch.interval-ms").
    std::string qualified(std::string_view tableName, std::string_view key)
    {
        return tableName.empty() ? std::string(key) : std::format("{}.{}", tableName, key);
    }

    // typeName with its article: "a string", "an integer". No conversions:
    // `max-passes = true` is a mistake, not a 1.
    template <typename T>
    std::optional<T> getScalar(const toml::table& table, std::string_view tableName,
        std::string_view key, std::string_view typeName, Errors& errors)
    {
        const toml::node* node = table.get(key);
        if (!node)
            return std::nullopt;
        if (auto value = node->value_exact<T>())
            return value;
        errors.add(*node, std::format("`{}` must be {}", qualified(tableName, key), typeName));
        return std::nullopt;
    }

    // Positive and small enough for an int: a huge TOML integer must not
    // wrap into a tiny one.
    std::optional<int> getPositiveInt(const toml::table& table, std::string_view tableName,
        std::string_view key, Errors& errors)
    {
        auto value = getScalar<int64_t>(table, tableName, key, "an integer", errors);
        if (!value)
            return std::nullopt;
        constexpr int kMax = std::numeric_limits<int>::max();
        if (*value <= 0 || *value > kMax) {
            errors.add(*table.get(key), std::format("`{}` must be an integer from 1 to {}", qualified(tableName, key), kMax));
            return std::nullopt;
        }
        return static_cast<int>(*value);
    }

    std::optional<std::vector<std::string>> getStringArray(
        const toml::table& table, std::string_view tableName, std::string_view key, Errors& errors)
    {
        const toml::node* node = table.get(key);
        if (!node)
            return std::nullopt;
        const toml::array* array = node->as_array();
        if (!array) {
            errors.add(*node, std::format("`{}` must be an array of strings", qualified(tableName, key)));
            return std::nullopt;
        }
        std::vector<std::string> values;
        for (const toml::node& element : *array) {
            if (auto s = element.value<std::string>()) {
                values.push_back(std::move(*s));
            } else {
                errors.add(element,
                    std::format("`{}` must contain only strings", qualified(tableName, key)));
                return std::nullopt;
            }
        }
        return values;
    }

    constexpr auto kTopLevelKeys = std::to_array<std::string_view>(
        { "main", "jobname", "engine", "output-dir", "tools", "tool", "shell-escape",
            "synctex", "halt-on-error", "preamble-cache", "max-passes", "timeout",
            "install-missing", "install-to", "texinputs", "bibinputs", "bstinputs", "indexstyle",
            "engine-args", "env", "content-filters", "diagnostics", "watch", "clean" });
    constexpr auto kEngineArgsKeys = std::to_array<std::string_view>({ "program", "extra-options" });
    constexpr auto kWatchKeys = std::to_array<std::string_view>({ "interval-ms", "extra-paths" });
    constexpr auto kCleanKeys = std::to_array<std::string_view>({ "extra-extensions" });
    constexpr auto kDiagnosticsKeys = std::to_array<std::string_view>(
        { "warnings-as-errors", "fail-on", "ignore" });
    constexpr auto kToolKeys = std::to_array<std::string_view>(
        { "name", "command", "triggers", "outputs", "working-dir" });

    // Where an unknown key probably belongs, or what it is a slip of.
    std::string keyAdvice(std::string_view key, std::string_view tableName, std::span<const std::string_view> known)
    {
        if (auto advice = didYouMean(key, known); !advice.empty())
            return advice;
        if (!tableName.empty())
            return std::ranges::contains(kTopLevelKeys, key)
                ? std::format("; `{}` goes above the first [table] of the file", key)
                : std::string { };
        const std::array<std::pair<std::string_view, std::span<const std::string_view>>, 4> tables { {
            { "engine-args", kEngineArgsKeys },
            { "watch", kWatchKeys },
            { "clean", kCleanKeys },
            { "diagnostics", kDiagnosticsKeys },
        } };
        for (const auto& [name, keys] : tables)
            if (std::ranges::contains(keys, key))
                return std::format("; it goes under [{}]", name);
        return { };
    }

    void warnUnknownKeys(const toml::table& table, std::string_view tableName,
        std::span<const std::string_view> known,
        const fs::path& sourceFile, std::vector<std::string>& warnings)
    {
        for (const auto& [key, node] : table) {
            if (std::ranges::contains(known, key.str()))
                continue;
            warnings.push_back(std::format("{}:{}: unknown key `{}`{}",
                sourceFile.string(), node.source().begin.line, qualified(tableName, key.str()),
                keyAdvice(key.str(), tableName, known)));
        }
    }

    // A name no diagnostic has matches nothing, so a CI check that relies
    // on it would pass whatever happens. Not an error: a config written for
    // a newer maketex may name categories this one lacks.
    void warnUnknownCategories(const toml::table& diagnostics, std::string_view key,
        const std::vector<std::string>& names, const fs::path& sourceFile,
        std::vector<std::string>& warnings)
    {
        using maketex::diagnostics::kKnownCategories;
        for (const auto& name : names) {
            if (std::ranges::contains(kKnownCategories, std::string_view(name)))
                continue;
            auto advice = didYouMean(name, kKnownCategories);
            if (advice.empty())
                advice = "; docs/ci.md lists the categories";
            warnings.push_back(std::format("{}:{}: `diagnostics.{}` names an unknown category, `{}`, which has no effect{}",
                sourceFile.string(), diagnostics.get(key)->source().begin.line, key, name, advice));
        }
    }

    fs::path resolveAgainst(const fs::path& base, const fs::path& p)
    {
        return p.is_absolute() ? p : base / p;
    }

    // Resolves a kpathsea search-path entry against baseDir while preserving
    // kpathsea's recursive "//" suffix (std::filesystem would collapse it).
    // Written with forward slashes on every platform: kpathsea's own
    // separator, which it accepts on Windows too.
    std::string resolveSearchEntry(const fs::path& base, std::string_view entry)
    {
        bool recursive = entry.ends_with("//");
        std::string_view stripped = recursive ? entry.substr(0, entry.size() - 2) : entry;
        if (stripped.empty())
            return recursive ? (base.generic_string() + "//") : base.generic_string();
        fs::path resolved = resolveAgainst(base, fs::path(stripped)).lexically_normal();
        std::string out = resolved.generic_string();
        if (recursive) {
            while (out.size() > 1 && out.back() == '/')
                out.pop_back();
            out += "//";
        }
        return out;
    }

    std::string withLeadingDot(std::string ext)
    {
        if (!ext.empty() && !ext.starts_with('.'))
            ext.insert(ext.begin(), '.');
        return ext;
    }

} // namespace

std::expected<Config, std::string> parseConfig(std::string_view toml,
    const fs::path& sourceFile)
{
    toml::table table;
    try {
        table = toml::parse(toml, sourceFile.string());
    } catch (const toml::parse_error& e) {
        return std::unexpected(std::format("{}:{}: {}",
            sourceFile.string(), e.source().begin.line,
            std::string_view(e.description())));
    }

    Config config;
    config.sourceFile = sourceFile;
    const fs::path baseDir = sourceFile.parent_path();
    Errors errors(sourceFile);

    warnUnknownKeys(table, "", kTopLevelKeys, sourceFile, config.warnings);

    if (auto main = getScalar<std::string>(table, "", "main", "a string", errors))
        config.main = resolveAgainst(baseDir, *main);

    if (auto job = getScalar<std::string>(table, "", "jobname", "a string", errors)) {
        if (job->empty())
            errors.add(*table.get("jobname"), "`jobname` must not be empty");
        else
            config.jobName = std::move(*job);
    }

    if (auto engine = getScalar<std::string>(table, "", "engine", "a string", errors)) {
        config.engine = parseEngineKind(*engine);
        if (!config.engine)
            errors.add(*table.get("engine"),
                std::format("unknown engine `{}` (expected pdflatex, xelatex, "
                            "or lualatex)",
                    *engine));
    }

    if (auto dir = getScalar<std::string>(table, "", "output-dir", "a string", errors))
        config.outputDir = resolveAgainst(baseDir, *dir);

    if (auto tools = getStringArray(table, "", "tools", errors)) {
        std::vector<ToolKind> kinds;
        for (const auto& name : *tools) {
            if (auto kind = parseToolKind(name))
                kinds.push_back(*kind);
            else
                errors.add(*table.get("tools"),
                    std::format("unknown tool `{}` (expected {})", name, kToolNames));
        }
        config.tools = std::move(kinds);
    }

    config.shellEscape = getScalar<bool>(table, "", "shell-escape", "a boolean", errors);
    config.synctex = getScalar<bool>(table, "", "synctex", "a boolean", errors);
    config.haltOnError = getScalar<bool>(table, "", "halt-on-error", "a boolean", errors);
    config.preambleCache = getScalar<bool>(table, "", "preamble-cache", "a boolean", errors);
    config.installMissing = getScalar<bool>(table, "", "install-missing", "a boolean", errors);
    if (auto name = getScalar<std::string>(table, "", "install-to", "a string", errors)) {
        config.installTo = parseInstallTarget(*name);
        if (!config.installTo)
            errors.add(*table.get("install-to"),
                std::format("unknown install-to `{}` (expected project, user, or system)", *name));
    }

    config.maxPasses = getPositiveInt(table, "", "max-passes", errors);
    config.timeoutSeconds = getPositiveInt(table, "", "timeout", errors);

    if (const toml::node* node = table.get("engine-args")) {
        if (const toml::table* engineArgs = node->as_table()) {
            warnUnknownKeys(*engineArgs, "engine-args",
                kEngineArgsKeys, sourceFile, config.warnings);
            config.engineProgram = getScalar<std::string>(*engineArgs, "engine-args", "program",
                "a string", errors);
            if (auto opts = getStringArray(*engineArgs, "engine-args", "extra-options", errors))
                config.engineOptions = std::move(*opts);
        } else {
            errors.add(*node, "`engine-args` must be a table");
        }
    }

    if (const toml::node* node = table.get("watch")) {
        if (const toml::table* watch = node->as_table()) {
            warnUnknownKeys(*watch, "watch", kWatchKeys,
                sourceFile, config.warnings);
            config.watchIntervalMs = getPositiveInt(*watch, "watch", "interval-ms", errors);
            if (auto paths = getStringArray(*watch, "watch", "extra-paths", errors)) {
                for (const auto& p : *paths)
                    config.watchExtraPaths.push_back(resolveAgainst(baseDir, p));
            }
        } else {
            errors.add(*node, "`watch` must be a table");
        }
    }

    if (const toml::node* node = table.get("clean")) {
        if (const toml::table* clean = node->as_table()) {
            warnUnknownKeys(*clean, "clean", kCleanKeys, sourceFile,
                config.warnings);
            if (auto exts = getStringArray(*clean, "clean", "extra-extensions", errors)) {
                for (auto& ext : *exts)
                    config.cleanExtraExtensions.push_back(withLeadingDot(std::move(ext)));
            }
        } else {
            errors.add(*node, "`clean` must be a table");
        }
    }

    auto readSearchList = [&](std::string_view key, std::vector<std::string>& dst) {
        if (auto paths = getStringArray(table, "", key, errors)) {
            for (const auto& entry : *paths)
                dst.push_back(resolveSearchEntry(baseDir, entry));
        }
    };
    readSearchList("texinputs", config.searchPaths.texInputs);
    readSearchList("bibinputs", config.searchPaths.bibInputs);
    readSearchList("bstinputs", config.searchPaths.bstInputs);
    readSearchList("indexstyle", config.searchPaths.indexStyle);

    if (const toml::node* node = table.get("env")) {
        if (const toml::table* envTable = node->as_table()) {
            for (const auto& [k, v] : *envTable) {
                if (auto s = v.value<std::string>())
                    config.extraEnv.emplace_back(std::string(k.str()), std::move(*s));
                else
                    errors.add(v, std::format("`env.{}` must be a string", k.str()));
            }
        } else {
            errors.add(*node, "`env` must be a table");
        }
    }

    if (const toml::node* node = table.get("content-filters")) {
        if (const toml::table* filters = node->as_table()) {
            for (const auto& [k, v] : *filters) {
                auto s = v.value<std::string>();
                if (!s) {
                    errors.add(v, std::format("`content-filters.{}` must be a string", k.str()));
                    continue;
                }
                try {
                    (void)std::regex(*s);
                } catch (const std::regex_error& e) {
                    errors.add(v, std::format("`content-filters.{}` is not a valid regex: {}", k.str(), e.what()));
                    continue;
                }
                std::string ext(k.str());
                if (ext.starts_with('.'))
                    ext.erase(ext.begin());
                config.contentFilters.emplace_back(std::move(ext), std::move(*s));
            }
        } else {
            errors.add(*node, "`content-filters` must be a table");
        }
    }

    if (const toml::node* node = table.get("diagnostics")) {
        if (const toml::table* diag = node->as_table()) {
            warnUnknownKeys(*diag, "diagnostics",
                kDiagnosticsKeys, sourceFile, config.warnings);
            config.warningsAsErrors = getScalar<bool>(*diag, "diagnostics", "warnings-as-errors",
                "a boolean", errors);
            if (auto list = getStringArray(*diag, "diagnostics", "fail-on", errors))
                config.failOn = std::move(*list);
            warnUnknownCategories(*diag, "fail-on", config.failOn, sourceFile, config.warnings);
            if (auto list = getStringArray(*diag, "diagnostics", "ignore", errors))
                config.ignoreWarnings = std::move(*list);
            warnUnknownCategories(*diag, "ignore", config.ignoreWarnings, sourceFile, config.warnings);
        } else {
            errors.add(*node, "`diagnostics` must be a table");
        }
    }

    if (const toml::node* node = table.get("tool")) {
        if (const toml::array* arr = node->as_array()) {
            for (const toml::node& elem : *arr) {
                const toml::table* t = elem.as_table();
                if (!t) {
                    errors.add(elem, "`tool` entries must be tables");
                    continue;
                }
                warnUnknownKeys(*t, "tool",
                    kToolKeys,
                    sourceFile, config.warnings);

                auto name = getScalar<std::string>(*t, "tool", "name", "a string", errors);
                auto cmd = getStringArray(*t, "tool", "command", errors);
                auto triggers = getStringArray(*t, "tool", "triggers", errors);
                auto outputs = getStringArray(*t, "tool", "outputs", errors);
                auto wd = getScalar<std::string>(*t, "tool", "working-dir", "a string", errors);

                if (name ? name->empty() : !t->contains("name"))
                    errors.add(elem, "`tool.name` is required and must be a non-empty string");
                if (cmd ? cmd->empty() : !t->contains("command"))
                    errors.add(elem, "`tool.command` is required and must be a non-empty array of strings");
                if (triggers ? triggers->empty() : !t->contains("triggers"))
                    errors.add(elem, "`tool.triggers` is required and must be a non-empty array of extensions");

                ToolWorkingDir workingDir = ToolWorkingDir::Output;
                if (wd) {
                    if (*wd == "output")
                        workingDir = ToolWorkingDir::Output;
                    else if (*wd == "source")
                        workingDir = ToolWorkingDir::Source;
                    else
                        errors.add(*t->get("working-dir"),
                            std::format("unknown `tool.working-dir` `{}` (expected output or source)", *wd));
                }

                if (name && !name->empty() && cmd && !cmd->empty() && triggers && !triggers->empty()) {
                    ToolRecipe recipe {
                        .name = std::move(*name),
                        .kind = InvokerKind::Custom,
                        .argv = std::move(*cmd),
                        .workingDir = workingDir,
                    };
                    for (auto& ext : *triggers)
                        recipe.triggerExtensions.push_back(withLeadingDot(std::move(ext)));
                    if (outputs) {
                        for (auto& ext : *outputs)
                            recipe.outputExtensions.push_back(withLeadingDot(std::move(ext)));
                    }
                    config.customTools.push_back(std::move(recipe));
                }
            }
        } else {
            errors.add(*node, "`tool` must be an array of tables (use `[[tool]]`)");
        }
    }

    if (!errors.empty())
        return std::unexpected(errors.join());
    return config;
}

std::expected<Config, std::string> loadConfig(const fs::path& path)
{
    std::ifstream file(path);
    if (!file)
        return std::unexpected(
            std::format("cannot read config file: {}", path.string()));
    std::ostringstream contents;
    contents << file.rdbuf();
    // Paths in the file are relative to it, and the engine does not run in
    // this directory: a relative --config must not leave them relative.
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    return parseConfig(contents.view(), ec ? path : absolute);
}

} // namespace maketex::cli
