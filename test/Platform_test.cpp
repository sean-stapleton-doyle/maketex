#include "Platform.h"

#include "test_utils.h"

#include <gtest/gtest.h>

#include <filesystem>

namespace fs = std::filesystem;
using maketex::cli::homeDirectory;
using maketex::test_utils::ScopedEnv;

TEST(HomeDirectory, isHomeWhenSet)
{
    ScopedEnv home("HOME", "/home/me");
    EXPECT_EQ(homeDirectory(), fs::path("/home/me"));
}

TEST(HomeDirectory, fallsBackToUserProfileOnWindowsOnly)
{
    ScopedEnv home("HOME", std::nullopt);
    ScopedEnv profile("USERPROFILE", "C:\\Users\\me");
#ifdef _WIN32
    EXPECT_EQ(homeDirectory(), fs::path("C:\\Users\\me"));
#else
    EXPECT_TRUE(homeDirectory().empty());
#endif
}
