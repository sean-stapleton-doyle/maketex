#include "maketex/BoundedOutput.h"

#include <gtest/gtest.h>

#include <string>

using maketex::BoundedOutput;

TEST(BoundedOutput, keepsEverythingWithoutALimit)
{
    BoundedOutput out;
    out.append("hello ");
    out.append("world");
    EXPECT_FALSE(out.truncated());
    EXPECT_EQ(out.take(), "hello world");
}

TEST(BoundedOutput, keepsOutputThatFitsExactly)
{
    BoundedOutput out(10);
    out.append("0123456789");
    EXPECT_FALSE(out.truncated());
    EXPECT_EQ(out.take(), "0123456789");
}

TEST(BoundedOutput, keepsTheStartAndEndAndSaysWhatWasDropped)
{
    BoundedOutput out(10);
    out.append("HEAD!");
    out.append(std::string(100, '.'));
    out.append("TAIL!");
    EXPECT_TRUE(out.truncated());
    EXPECT_EQ(out.take(), "HEAD!\n[maketex: 100 bytes of output omitted]\nTAIL!");
}

TEST(BoundedOutput, manySmallAppendsDropTheSameAsOneLarge)
{
    // Streaming in pipe-sized reads must not change what survives.
    BoundedOutput streamed(64);
    std::string all;
    for (int i = 0; i < 10'000; ++i) {
        auto chunk = std::to_string(i) + "\n";
        all += chunk;
        streamed.append(chunk);
    }
    BoundedOutput whole(64);
    whole.append(all);
    auto kept = streamed.take();
    EXPECT_EQ(kept, whole.take());
    EXPECT_TRUE(kept.starts_with("0\n1\n2\n"));
    EXPECT_TRUE(kept.ends_with("9998\n9999\n"));
    EXPECT_LT(kept.size(), 64u + 60u); // the kept bytes plus the marker line
}

TEST(BoundedOutput, takeLeavesItEmpty)
{
    BoundedOutput out(4);
    out.append("abcdefgh");
    (void)out.take();
    EXPECT_EQ(out.take(), "");
}
