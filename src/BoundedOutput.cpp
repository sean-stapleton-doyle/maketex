#include "maketex/BoundedOutput.h"

#include <format>
#include <utility>

namespace maketex {

void BoundedOutput::append(std::string_view data)
{
    if (!m_overflowed) {
        m_head.append(data);
        if (!m_limit || m_head.size() <= *m_limit)
            return;
        // First overflow: everything past the first half becomes the tail.
        m_overflowed = true;
        const auto half = *m_limit / 2;
        m_tail = m_head.substr(half);
        m_head.resize(half);
        trimTail(0);
        return;
    }
    m_tail.append(data);
    // Trimming copies the tail, so let it grow to twice its size first.
    trimTail(*m_limit - *m_limit / 2);
}

void BoundedOutput::trimTail(std::size_t slack)
{
    const auto keep = *m_limit - *m_limit / 2;
    if (m_tail.size() <= keep + slack)
        return;
    const auto drop = m_tail.size() - keep;
    m_dropped += drop;
    m_tail.erase(0, drop);
}

std::string BoundedOutput::take()
{
    if (!m_overflowed)
        return std::exchange(m_head, { });
    trimTail(0);
    auto out = std::exchange(m_head, { });
    if (!out.empty() && out.back() != '\n')
        out += '\n';
    out += std::format("[maketex: {} bytes of output omitted]\n", std::exchange(m_dropped, 0));
    out += std::exchange(m_tail, { });
    m_overflowed = false;
    return out;
}

} // namespace maketex
