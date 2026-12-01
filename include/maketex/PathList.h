#pragma once

namespace maketex {

// The separator in PATH-style lists, kpathsea's TEXINPUTS, BIBINPUTS and
// TEXFORMATS included: ';' on Windows, where ':' follows a drive letter,
// and ':' everywhere else.
#ifdef _WIN32
inline constexpr char kPathListSeparator = ';';
#else
inline constexpr char kPathListSeparator = ':';
#endif

} // namespace maketex
