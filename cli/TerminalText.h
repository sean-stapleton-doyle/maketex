#pragma once

#include <string>
#include <string_view>

namespace maketex::cli {

// Text from outside maketex (a tool's output, a download error, a release
// tag) made safe to print on a terminal. Control characters could move
// the cursor, rewrite earlier lines or send escape sequences to the
// terminal itself, so each is shown as \xNN instead: C0 controls other
// than tab and newline (a carriage return only where it ends a CRLF line),
// DEL, and the C1 controls U+0080 to U+009F as UTF-8 encodes them.
std::string terminalSafe(std::string_view text);

} // namespace maketex::cli
