#pragma once

#include <filesystem>
#include <vector>

namespace maketex {

// Which files maketex may open because a build named them.
//
// The engine writes the .fls, .aux and .log, so a document controls the
// paths they name: a forged one can name /dev/zero, a FIFO, or a file
// elsewhere on the host. maketex only hashes and parses what it opens, so
// nothing leaks, but a FIFO hangs the build and a device or a large file
// burns CPU and memory. A server building untrusted documents confines
// those reads to the project and the TeX installation.
//
// Containment only: callers also refuse anything that is not a regular
// file (see FileStateTracker and detail::forEachLine), confined or not.
//
// Paths are compared after resolving symlinks and "..", so a link inside a
// root that leads out of it is refused. A document that could create links
// or swap files between the check and the open (one allowed to run any
// program) is outside what this guards; the sandbox is what stops that.
class ReadGuard {
public:
    // Unconfined: any path.
    ReadGuard() = default;

    // Confined: only paths inside one of roots.
    explicit ReadGuard(const std::vector<std::filesystem::path>& roots);

    bool allows(const std::filesystem::path& path) const;
    bool confined() const { return m_confined; }

private:
    bool m_confined = false;
    std::vector<std::filesystem::path> m_roots; // resolved
};

} // namespace maketex
