#pragma once

#include <filesystem>

namespace maketex::cli {

// The handful of operating-system questions the CLI asks, answered the
// same way on POSIX and Windows.

// Whether a standard stream is attached to a terminal (a console on
// Windows), not a pipe or file.
bool stdinIsTerminal();
bool stdoutIsTerminal();
bool stderrIsTerminal();

// Whether the environment asks for plain text: NO_COLOR is set, or
// TERM=dumb, a terminal that shows escape sequences as text.
bool colorUnwanted();

// Whether this process may create files in dir. On Windows permissions are
// ACLs that no mode-bit check sees, so this tries creating a file.
bool isWritableDirectory(const std::filesystem::path& dir);

int processId();

// The user's home directory: HOME, or on Windows (where HOME is usually
// unset) USERPROFILE. Empty when neither is set.
std::filesystem::path homeDirectory();

} // namespace maketex::cli
