#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace maketex::cli {

// What to do in maketex instead of the latexmk option arg ("-pvc",
// "-outdir=build", "--pdf"), as a hint; nullopt when arg is not one of the
// common ones. Some, like -o, mean something in maketex: ask only about
// arguments it does not have.
std::optional<std::string> latexmkAdvice(std::string_view arg);

} // namespace maketex::cli
