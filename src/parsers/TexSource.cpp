#include "maketex/parsers/TexSource.h"

#include "maketex/RegularFile.h"

#include <istream>

namespace maketex {

namespace {

    constexpr std::size_t kMaxSourceBytes = std::size_t { 1024 } * 1024;

} // namespace

std::string_view stripTexComment(std::string_view line)
{
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (line[i] == '\\') {
            ++i; // skip the escaped character (\%)
            continue;
        }
        if (line[i] == '%')
            return line.substr(0, i);
    }
    return line;
}

std::string readTexSource(const std::filesystem::path& file, const ReadGuard& guard)
{
    auto opened = RegularFile::open(file, guard);
    if (!opened)
        return { };
    auto& in = opened->stream();
    std::string text;
    std::string line;
    while (text.size() < kMaxSourceBytes && std::getline(in, line)) {
        text += stripTexComment(line);
        text += '\n';
    }
    return text;
}

} // namespace maketex
