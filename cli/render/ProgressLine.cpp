#include "render/ProgressLine.h"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include <algorithm>
#include <ostream>
#include <utility>

namespace maketex::cli {

ProgressLine::ProgressLine(std::string document, std::ostream& out)
    : m_document(std::move(document))
    , m_out(out)
{
}

void ProgressLine::update(const BuildEvent& event)
{
    switch (event.kind) {
    case BuildEvent::Kind::PassStarted: {
        auto activity = "pass " + std::to_string(event.pass);
        if (!m_rerunReason.empty())
            activity += "  ·  " + std::exchange(m_rerunReason, { });
        draw(activity);
        break;
    }
    case BuildEvent::Kind::ToolStarted:
        draw(event.toolName);
        break;
    case BuildEvent::Kind::RerunScheduled:
        m_rerunReason = event.detail;
        break;
    case BuildEvent::Kind::WaitingForLock:
        draw("waiting for another build to finish");
        break;
    case BuildEvent::Kind::PassFinished:
    case BuildEvent::Kind::ToolFinished:
    case BuildEvent::Kind::SkippedUpToDate:
        clear();
        break;
    }
}

void ProgressLine::clear()
{
    if (!m_drawn)
        return;
    m_out << "\r\x1b[2K" << std::flush;
    m_drawn = false;
}

void ProgressLine::draw(const std::string& activity)
{
    using namespace ftxui;
    clear();
    // One column short of the terminal's width: filling the last one moves
    // some terminals to the next line, out of reach of the redraw.
    const int width = std::max(1, Terminal::Size().dimx - 1);
    auto line = hbox(text("maketex ") | bold, text(m_document),
        text("  ·  " + activity) | dim);
    auto screen = Screen::Create(Dimension::Fixed(width), Dimension::Fixed(1));
    Render(screen, line);
    m_out << screen.ToString() << std::flush;
    m_drawn = true;
}

BuildObserver announceWaiting(const BuildOptions& build, std::ostream& err)
{
    return [document = build.texFile.filename().string(), &err](const BuildEvent& event) {
        if (event.kind == BuildEvent::Kind::WaitingForLock)
            err << "maketex: waiting for another build of " << document << " to finish\n"
                << std::flush;
    };
}

} // namespace maketex::cli
