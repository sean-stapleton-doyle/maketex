#include "maketex/tools/InputLocator.h"

#include "maketex/PathList.h"
#include "maketex/ProcessRunner.h"

#include <algorithm>
#include <cstdlib>
#include <system_error>

namespace maketex {

namespace fs = std::filesystem;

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

} // namespace maketex
