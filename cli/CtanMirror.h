#pragma once

#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace maketex::cli {

// The package repository recorded in a TeX Live tree's package database
// ("opt_location"), or empty.
std::string configuredRepository(const std::filesystem::path& tree);

// Whether repository is CTAN's redirector, which sends every request to a
// mirror nearby without checking that the mirror is up.
bool isCtanRedirector(std::string_view repository);

// The address of a CTAN mirror that just answered, found by following the
// redirector; nullopt when none did or curl is not installed.
std::optional<std::string> findMirror(const std::stop_token& stop = { });

// The `--repository <url>` arguments tlmgr should run with. tlmgr retries a
// mirror that does not answer for ten minutes before it gives up, so when
// the TeX installation uses the redirector, this names a mirror that just
// answered. Empty when tlmgr should use its own setting: the user chose a
// repository, or no mirror could be checked (offline, no curl).
//
// forUserTree: the arguments are for a user-mode tree, which does not know
// the repository chosen for the installation, so that one is named too.
std::vector<std::string> repositoryArguments(bool forUserTree = false,
    const std::stop_token& stop = { });

} // namespace maketex::cli
