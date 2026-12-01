#pragma once

#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace maketex {

// Collects one output stream of a process, keeping at most about `limit`
// bytes of it. Past the limit it keeps the first and the last half and
// drops the middle: the start holds a run's early warnings, the end its
// fatal error. A document printing gigabytes (\loop\message{...}) then
// costs a bounded amount of memory while its pipe is still drained, so it
// never blocks writing. No limit keeps everything.
class BoundedOutput {
public:
    explicit BoundedOutput(std::optional<std::size_t> limit = std::nullopt)
        : m_limit(limit.value_or(std::numeric_limits<std::size_t>::max()))
    {
    }

    void append(std::string_view data);

    // True once anything was dropped (until take()).
    bool truncated() const { return m_overflowed; }

    // The kept output; when the middle was dropped, a line in its place
    // says how many bytes went. Leaves this buffer empty.
    std::string take();

private:
    void trimTail(std::size_t slack);

    std::size_t m_limit; // the largest size_t when there is no limit
    std::string m_head;
    std::string m_tail;
    std::size_t m_dropped = 0;
    bool m_overflowed = false;
};

} // namespace maketex
