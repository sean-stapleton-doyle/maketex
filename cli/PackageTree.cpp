#include "PackageTree.h"

#include "CtanMirror.h"
#include "TerminalText.h"

#include "maketex/Process.h"
#include "maketex/build/Containment.h"
#include "maketex/build/OutputDir.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace maketex::cli {

namespace {

    constexpr std::string_view kAuxTrees = "TEXMFAUXTREES";

    fs::path packageDatabase(const fs::path& tree) { return tree / "tlpkg" / "texlive.tlpdb"; }

    fs::path fontMap(const fs::path& tree)
    {
        return tree / "fonts" / "map" / "pdftex" / "updmap" / "pdftex.map";
    }

    // The packages tlmgr has recorded as installed in tree.
    std::set<std::string> installedIn(const fs::path& tree)
    {
        constexpr std::string_view kName = "name ";
        std::set<std::string> names;
        std::ifstream in(packageDatabase(tree));
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (line.starts_with(kName))
                names.insert(line.substr(kName.size()));
        }
        return names;
    }

    // Runs args, sending what it printed to log if it fails.
    bool runLogged(const std::vector<std::string>& args, const Environment& env, std::ostream& log)
    {
        try {
            auto r = Process(args, { }, env).wait({ .timeout = std::chrono::minutes(10) });
            if (r.exitCode != 0)
                log << terminalSafe(r.stdoutOutput) << terminalSafe(r.stderrOutput);
            return r.exitCode == 0;
        } catch (const std::system_error& e) {
            log << "maketex: cannot run " << args.front() << ": " << terminalSafe(e.what()) << "\n";
            return false;
        }
    }

    void setVariable(Environment& env, std::string_view name, std::string value)
    {
        auto it = std::ranges::find(env, name, &Environment::value_type::first);
        if (it != env.end())
            it->second = std::move(value);
        else
            env.emplace_back(std::string(name), std::move(value));
    }

} // namespace

std::optional<InstallTarget> parseInstallTarget(std::string_view name)
{
    if (name == "system")
        return InstallTarget::System;
    if (name == "user")
        return InstallTarget::User;
    if (name == "project")
        return InstallTarget::Project;
    return std::nullopt;
}

fs::path projectPackageTree(const fs::path& projectDir)
{
    return projectDir / ".maketex" / "texmf";
}

bool isPackageTree(const fs::path& tree)
{
    std::error_code ec;
    return fs::is_regular_file(packageDatabase(tree), ec);
}

bool isSearchablePath(const fs::path& tree)
{
#ifdef _WIN32
    constexpr std::string_view kSpecial = ",{}$;";
#else
    constexpr std::string_view kSpecial = ",{}$:;";
#endif
    return tree.generic_string().find_first_of(kSpecial) == std::string::npos;
}

std::string auxTreesWith(const fs::path& tree, std::string_view current)
{
    auto value = tree.generic_string() + ",";
    if (current.empty() || current == "{}")
        return value;
    value += current;
    // The value is pasted in front of the next tree in TEXMF's list.
    if (!value.ends_with(','))
        value += ',';
    return value;
}

std::string kpseValue(const std::string& variable, const Environment& env)
{
    try {
        auto r = Process(std::vector<std::string> { "kpsewhich", "-var-value=" + variable }, { }, env)
                     .wait({ .timeout = std::chrono::seconds(5) });
        if (r.exitCode != 0)
            return { };
        auto& value = r.stdoutOutput;
        value.erase(std::ranges::find_if(value, [](char c) { return c == '\r' || c == '\n'; }), value.end());
        return value;
    } catch (const std::system_error&) {
        return { }; // not installed
    }
}

fs::path firstTree(std::string_view value)
{
#ifdef _WIN32
    constexpr std::string_view kSeparators = ",;}";
#else
    constexpr std::string_view kSeparators = ",:;}";
#endif
    while (value.starts_with('{') || value.starts_with('!'))
        value.remove_prefix(1);
    return fs::path(value.substr(0, value.find_first_of(kSeparators)));
}

Environment projectTreeEnv(const InstallDestination& destination)
{
    auto env = destination.env;
    // The user's own font map settings live in TEXMFCONFIG, which is about
    // to point elsewhere: list it as a tree so updmap still reads them.
    auto userConfig = kpseValue("TEXMFCONFIG", env);
    auto it = std::ranges::find(env, kAuxTrees, &Environment::value_type::first);
    auto trees = it != env.end() ? it->second : auxTreesWith(destination.projectTree, { });
    if (!userConfig.empty())
        trees += userConfig + ",";
    setVariable(env, kAuxTrees, std::move(trees));
    const auto tree = destination.projectTree.generic_string();
    setVariable(env, "TEXMFVAR", tree);
    setVariable(env, "TEXMFCONFIG", tree);
    return env;
}

TreeInstall installIntoTree(const std::vector<std::string>& packages,
    const fs::path& tree, const Environment& env, std::ostream& log, const std::stop_token& stop)
{
    const std::vector<std::string> userMode { "--usermode", "--usertree", tree.generic_string() };
    const WaitLimits limits { .timeout = std::chrono::minutes(10), .stop = stop };
    auto failed = [&log](TlmgrFailure failure) {
        logFailure(failure, log);
        return TreeInstall { .failure = std::move(failure) };
    };
    const bool ofProject = tree.parent_path().filename() == ".maketex";
    if (std::error_code ec; ofProject && fs::exists(tree, ec)) {
        // The tree may have come with the project: tlmgr would write
        // through any link in it.
        if (auto problem = build::checkContainment(tree, tree, tree)) {
            return failed({ .detail = "not installing into this project's packages: " + terminalSafe(*problem) });
        }
    }
    if (!isPackageTree(tree)) {
        auto setUp = userMode; // makes the directories too
        setUp.emplace_back("init-usertree");
        if (auto run = runTlmgr(std::move(setUp), limits, env); !run)
            return failed(std::move(run.error()));
        // A project's tree stays out of its repository, also where no build
        // output shares the directory.
        if (ofProject)
            build::ignoreInVersionControl(tree.parent_path());
    }
    auto install = userMode;
    const auto repository = repositoryArguments(/*forUserTree=*/true, stop);
    install.insert(install.end(), repository.begin(), repository.end());
    install.emplace_back("install");
    install.insert(install.end(), packages.begin(), packages.end());
    if (auto run = runTlmgr(std::move(install), limits, env); !run)
        return failed(std::move(run.error()));

    // tlmgr exits 0 even when it refuses a package in user mode.
    TreeInstall result { .succeeded = true };
    const auto installed = installedIn(tree);
    std::ranges::copy_if(packages, std::back_inserter(result.refused),
        [&](const std::string& package) { return !installed.contains(package); });
    return result;
}

void refreshFontMaps(const InstallDestination& destination,
    const std::vector<fs::path>& systemRoots, std::ostream& log)
{
    const auto map = fontMap(destination.projectTree);
    std::error_code ec;
    const auto built = fs::last_write_time(map, ec);
    if (ec)
        return; // no font package in this project
    const bool stale = std::ranges::any_of(systemRoots, [&](const fs::path& root) {
        std::error_code missing;
        auto written = fs::last_write_time(fontMap(root), missing);
        return root != destination.projectTree && !missing && written > built;
    });
    if (!stale)
        return;
    if (!runLogged({ "updmap-user", "--quiet" }, projectTreeEnv(destination), log)) {
        log << "maketex: could not refresh this project's font maps; a font installed recently "
               "may be missing from the PDF\n";
        return;
    }
    // updmap leaves a map that did not change alone.
    fs::last_write_time(map, fs::file_time_type::clock::now(), ec);
}

} // namespace maketex::cli
