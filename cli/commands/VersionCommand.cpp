#include "commands/VersionCommand.h"

#include "CliArgs.h"
#include "commands/UpdateCommand.h"

#include "maketex/Build.h"

#include <format>
#include <ostream>

namespace maketex::cli {

std::string versionLine()
{
    return std::format("maketex {} ({})", maketex::version(),
        releaseTarget().value_or("unknown platform"));
}

int runVersionCommand(std::ostream& out)
{
    out << versionLine() << "\n";
    return kExitSuccess;
}

} // namespace maketex::cli
