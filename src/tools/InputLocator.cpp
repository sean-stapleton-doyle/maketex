#include "maketex/tools/InputLocator.h"

#include "maketex/PathList.h"
#include "maketex/ProcessRunner.h"

#include <algorithm>
#include <cstdlib>
#include <regex>
#include <set>
#include <system_error>

namespace maketex {

namespace fs = std::filesystem;

namespace {

    // The patterns "a{b,c}d" stands for: "abd" and "acd". Braces nest.
    std::vector<std::string> expandBraces(std::string pattern)
    {
        std::vector<std::string> done;
        std::vector<std::string> pending { std::move(pattern) };
        while (!pending.empty()) {
            const std::string current = std::move(pending.back());
            pending.pop_back();
            const auto open = current.find('{');
            int depth = 0;
            std::vector<std::size_t> cuts { open }; // the {, each comma, the }
            for (auto i = open; i < current.size(); ++i) {
                if (current[i] == '{')
                    ++depth;
                else if (current[i] == '}')
                    --depth;
                const bool closed = depth == 0;
                if (closed || (current[i] == ',' && depth == 1))
                    cuts.push_back(i);
                if (closed)
                    break;
            }
            if (open == std::string::npos || depth != 0) {
                done.push_back(current);
                continue;
            }
            for (std::size_t i = 0; i + 1 < cuts.size(); ++i)
                pending.push_back(current.substr(0, open)
                    + current.substr(cuts[i] + 1, cuts[i + 1] - cuts[i] - 1)
                    + current.substr(cuts.back() + 1));
        }
        return done;
    }

    // One path component of a pattern, as a regular expression.
    std::regex componentRegex(std::string_view component)
    {
        std::string expression;
        for (std::size_t i = 0; i < component.size(); ++i) {
            const char c = component[i];
            const auto close = c == '[' ? component.find(']', i + 2) : std::string_view::npos;
            if (c == '*') {
                expression += ".*";
            } else if (c == '?') {
                expression += '.';
            } else if (close != std::string_view::npos) {
                std::string set { component.substr(i + 1, close - i - 1) };
                if (set.front() == '!')
                    set.front() = '^';
                expression += '[' + set + ']';
                i = close;
            } else {
                if (std::string_view { "\\^$.|?*+()[]{}" }.contains(c))
                    expression += '\\';
                expression += c;
            }
        }
        return std::regex(expression);
    }

    // What component names in each of dirs.
    std::vector<fs::path> matchesIn(const std::vector<fs::path>& dirs, const std::string& component)
    {
        std::vector<fs::path> matches;
        if (component.find_first_of("*?[") == std::string::npos) {
            for (const auto& dir : dirs)
                matches.push_back(dir / component);
            return matches;
        }
        const auto wanted = componentRegex(component);
        for (const auto& dir : dirs) {
            std::error_code ec;
            for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
                const auto name = it->path().filename().string();
                if (name.starts_with('.') && !component.starts_with('.'))
                    continue;
                if (std::regex_match(name, wanted))
                    matches.push_back(it->path());
            }
        }
        return matches;
    }

} // namespace

std::vector<std::pair<std::string, std::string>> toolSearchEnv(
    const fs::path& texDir,
    const std::vector<std::pair<std::string, std::string>>& extraEnv)
{
    auto extraLookup = [&](std::string_view key) -> std::optional<std::string_view> {
        for (const auto& [k, v] : extraEnv)
            if (k == key)
                return v;
        return std::nullopt;
    };

    std::vector<std::pair<std::string, std::string>> env;
    for (const char* var : { "BIBINPUTS", "BSTINPUTS", "TEXINPUTS", "INDEXSTYLE" }) {
        std::string value = texDir.string() + kPathListSeparator;
        if (auto overridden = extraLookup(var))
            value += *overridden;
        else if (const char* existing = std::getenv(var); existing && *existing)
            value += existing;
        env.emplace_back(var, std::move(value));
    }
    for (const auto& [k, v] : extraEnv) {
        if (std::ranges::find(env, k, &std::pair<std::string, std::string>::first) == env.end())
            env.emplace_back(k, v);
    }
    return env;
}

std::optional<fs::path> locateToolInput(std::string_view name,
    std::string_view extension,
    const EngineInvocation& inv,
    std::optional<std::string_view> kpsewhichFormat,
    const ProcessRunner& runner)
{
    fs::path file { name };
    if (file.empty())
        return std::nullopt;
    if (!file.has_extension())
        file += extension;

    std::error_code ec;
    if (file.is_absolute())
        return fs::is_regular_file(file, ec) ? std::optional { file } : std::nullopt;
    for (const auto& dir : { inv.texFile.parent_path(), inv.outputDir }) {
        auto candidate = dir / file;
        if (fs::is_regular_file(candidate, ec))
            return candidate;
    }
    if (!kpsewhichFormat)
        return std::nullopt;

    try {
        ProcessLaunchSpec spec {
            .argv = {
                "kpsewhich",
                "-format=" + std::string(*kpsewhichFormat),
                file.string(),
            },
            .workingDir = inv.outputDir,
            .extraEnv = toolSearchEnv(inv.texFile.parent_path(), inv.extraEnv),
            .limits = { .timeout = kKpsewhichTimeout },
        };
        auto result = runner ? runner(spec) : runSystemProcess(spec);
        auto found = result.stdoutOutput;
        while (!found.empty() && (found.back() == '\n' || found.back() == '\r'))
            found.pop_back();
        if (result.exitCode != 0 || found.empty())
            return std::nullopt;
        fs::path resolved { found };
        // kpsewhich answers relative to its working directory (outputDir)
        // for files found via a relative search path entry.
        return resolved.is_absolute() ? resolved : inv.outputDir / resolved;
    } catch (const std::system_error&) {
        return std::nullopt; // kpsewhich not installed
    }
}

std::vector<fs::path> globFiles(std::string_view pattern, const fs::path& dir)
{
    std::set<fs::path> found;
    for (const auto& each : expandBraces(std::string(pattern))) {
        const fs::path path { each };
        std::vector<fs::path> matches { path.is_absolute() ? path.root_path() : dir };
        try {
            const fs::path relative = path.relative_path();
            for (const auto& component : relative)
                matches = matchesIn(matches, component.string());
        } catch (const std::regex_error&) {
            continue; // a [set] that is none, such as [z-a]: matches nothing
        }
        for (const auto& match : matches) {
            std::error_code ec;
            if (fs::is_regular_file(match, ec))
                found.insert(match);
        }
    }
    return { found.begin(), found.end() };
}

} // namespace maketex
