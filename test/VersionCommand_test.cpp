#include "commands/VersionCommand.h"

#include "CliArgs.h"
#include "commands/UpdateCommand.h"

#include "maketex/Build.h"

#include <gtest/gtest.h>

#include <sstream>
#include <string>

using maketex::cli::kExitSuccess;
using maketex::cli::platformName;
using maketex::cli::runVersionCommand;
using maketex::cli::versionLine;

TEST(VersionCommand, namesTheVersionAndPlatform)
{
    ASSERT_TRUE(platformName());
    EXPECT_EQ(versionLine(),
        "maketex " + std::string(maketex::version()) + " (" + *platformName() + ")");
}

TEST(VersionCommand, printsOneLine)
{
    std::ostringstream out;
    EXPECT_EQ(runVersionCommand(out), kExitSuccess);
    EXPECT_EQ(out.str(), versionLine() + "\n");
}
