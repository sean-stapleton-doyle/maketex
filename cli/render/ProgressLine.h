#pragma once

#include "maketex/BuildEvent.h"

#include <iosfwd>
#include <string>

namespace maketex::cli {

// One line on a terminal telling what a build is doing, redrawn in place.
// It is on screen only while a program runs: whatever is printed between
// two programs, or after the build, starts on a clean line.
class ProgressLine {
public:
    ProgressLine(std::string document, std::ostream& out);

    void update(const BuildEvent& event);
    void clear();

private:
    void draw(const std::string& activity);

    std::string m_document;
    std::ostream& m_out;
    std::string m_rerunReason;
    bool m_drawn = false;
};

} // namespace maketex::cli
