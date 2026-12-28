// Builds a document that does not exist, which reaches the engine, the state
// database and the process code.

#include "maketex/Build.h"

#include <filesystem>
#include <iostream>

int main()
{
    const auto dir = std::filesystem::temp_directory_path() / "maketex-consumer";
    maketex::BuildOptions options;
    options.texFile = dir / "missing.tex";
    options.outputDir = dir / "out";
    options.engine = maketex::EngineKind::PdfLaTeX;
    options.processRunner = [](const maketex::ProcessLaunchSpec&) {
        return maketex::ProcessResult { .exitCode = 1 };
    };
    const auto result = maketex::runBuild(options);
    std::cout << "maketex " << maketex::version() << ": " << result.lastError << "\n";
    std::filesystem::remove_all(dir);
    return result.success ? 1 : 0;
}
