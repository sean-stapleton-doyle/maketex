#pragma once

#include <iosfwd>
#include <string>

namespace maketex::cli {

// "maketex 1.1.0 (macos-arm64)": the version and the platform this binary
// was built for, for bug reports. `--version` stays the bare number that
// scripts parse.
std::string versionLine();

// Prints versionLine() to `out`. Always succeeds.
int runVersionCommand(std::ostream& out);

} // namespace maketex::cli
