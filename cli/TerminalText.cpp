#include "TerminalText.h"

#include <format>

namespace maketex::cli {

std::string terminalSafe(std::string_view text)
{
    std::string safe;
    safe.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        auto byte = static_cast<unsigned char>(text[i]);
        bool crlf = byte == '\r' && i + 1 < text.size() && text[i + 1] == '\n';
        bool c0 = byte < 0x20 && byte != '\t' && byte != '\n' && !crlf;
        bool c1 = byte == 0xC2 && i + 1 < text.size() && static_cast<unsigned char>(text[i + 1]) >= 0x80
            && static_cast<unsigned char>(text[i + 1]) <= 0x9F;
        if (c0 || byte == 0x7F) {
            safe += std::format("\\x{:02x}", byte);
        } else if (c1) {
            safe += std::format("\\x{:02x}\\x{:02x}", byte, static_cast<unsigned char>(text[i + 1]));
            ++i;
        } else {
            safe += text[i];
        }
    }
    return safe;
}

} // namespace maketex::cli
