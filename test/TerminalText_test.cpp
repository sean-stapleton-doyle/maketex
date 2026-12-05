#include "TerminalText.h"

#include <gtest/gtest.h>

using maketex::cli::terminalSafe;

TEST(TerminalTextTest, ordinaryTextIsUnchanged)
{
    EXPECT_EQ(terminalSafe("tlmgr: package repository https://mirror/ (verified)\n\tdone"),
        "tlmgr: package repository https://mirror/ (verified)\n\tdone");
    EXPECT_EQ(terminalSafe("crlf line\r\nnext"), "crlf line\r\nnext");
    EXPECT_EQ(terminalSafe("caf\xc3\xa9 \xe2\x9c\x93"), "caf\xc3\xa9 \xe2\x9c\x93");
}

TEST(TerminalTextTest, escapeSequencesAreShownNotSent)
{
    // Sets the window title, then clears the screen.
    EXPECT_EQ(terminalSafe("v1\x1b]0;pwned\x07\x1b[2J"), "v1\\x1b]0;pwned\\x07\\x1b[2J");
}

TEST(TerminalTextTest, aLoneCarriageReturnCannotOverwriteTheLine)
{
    EXPECT_EQ(terminalSafe("real error\rfake"), "real error\\x0dfake");
}

TEST(TerminalTextTest, deleteAndC1ControlsAreShownToo)
{
    EXPECT_EQ(terminalSafe("a\x7f"), "a\\x7f");
    // U+009B, a single-character CSI some terminals honour.
    EXPECT_EQ(terminalSafe("\xc2\x9b"
                           "2J"),
        "\\xc2\\x9b2J");
    // U+00A0 is printable and stays.
    EXPECT_EQ(terminalSafe("\xc2\xa0"), "\xc2\xa0");
}

TEST(TerminalTextTest, aTruncatedSequenceAtTheEndIsKept)
{
    EXPECT_EQ(terminalSafe("end\xc2"), "end\xc2");
}
