#pragma once

#include "Tlmgr.h"

#include <filesystem>
#include <optional>
#include <ostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace maketex::cli {

// Where missing packages are installed (`install-to`).
enum class InstallTarget {
    System, // the TeX installation itself; sudo when root owns it
    User, // TEXMFHOME, which every project and editor sees
    Project, // <project>/.maketex/texmf, which only maketex's builds see
};
std::optional<InstallTarget> parseInstallTarget(std::string_view name);

using Environment = std::vector<std::pair<std::string, std::string>>;

struct InstallDestination {
    // Unset: the TeX installation when this user can write to it, else
    // TEXMFHOME.
    std::optional<InstallTarget> target;
    std::filesystem::path projectTree; // set for Project
    // The environment builds run in: it decides what kpsewhich answers.
    Environment env;
};

// A project's own package tree. A tree that exists is used by every build
// of the project, whether or not `install-to` still says so.
std::filesystem::path projectPackageTree(const std::filesystem::path& projectDir);

// Whether tlmgr has set tree up for user-mode installs.
bool isPackageTree(const std::filesystem::path& tree);

// Whether kpathsea can be told to search tree: its path lists have no way
// to quote the characters they are written with.
bool isSearchablePath(const std::filesystem::path& tree);

// The TEXMFAUXTREES value that makes TeX search tree before every other
// tree and keeps current, the trees already listed there ("{}" when none).
std::string auxTreesWith(const std::filesystem::path& tree, std::string_view current);

// What kpsewhich says variable holds under env; empty if it cannot say.
std::string kpseValue(const std::string& variable, const Environment& env);

// The first directory of a TEXMFHOME value, which may be a list.
std::filesystem::path firstTree(std::string_view value);

// The environment for tlmgr and updmap to work on a project's tree. The
// font maps and settings they write go to that tree as well, not to the
// user's own, where they would change every other document.
Environment projectTreeEnv(const InstallDestination& destination);

// `tlmgr --usermode install packages` into tree, setting it up first when
// needed.
struct TreeInstall {
    bool succeeded = false;
    // Packages tlmgr left out although it succeeded: those with programs or
    // fixed locations can only go into the TeX installation.
    std::vector<std::string> refused;
    // Why, when it did not succeed.
    std::optional<TlmgrFailure> failure;
};
TreeInstall installIntoTree(const std::vector<std::string>& packages,
    const std::filesystem::path& tree, const Environment& env, std::ostream& log,
    const std::stop_token& stop = { });

// Rebuilds a project tree's font maps when one in systemRoots is newer. The
// project's map hides the others, so without this a font package installed
// for the whole system later would have no map in this project.
void refreshFontMaps(const InstallDestination& destination,
    const std::vector<std::filesystem::path>& systemRoots, std::ostream& log);

} // namespace maketex::cli
