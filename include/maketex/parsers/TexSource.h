#pragma once

#include "maketex/ReadGuard.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace maketex {

// The part of a TeX source line before its comment (an unescaped %).
std::string_view stripTexComment(std::string_view line);

// A TeX source file with its comments removed, read through guard (see
// RegularFile) and cut off at about 1 MB; empty if it cannot be read.
std::string readTexSource(const std::filesystem::path& file, const ReadGuard& guard);

} // namespace maketex
