#pragma once

#include <atomic>
#include <csignal>
#include <stop_token>
#include <thread>

namespace maketex::cli {

// Turns SIGINT, SIGTERM, SIGHUP, and SIGQUIT into a stop request, so stopping maketex
// stops the engine or tool it is running instead of orphaning it (TeX would
// otherwise keep running — forever, for a document that loops).
//
// The signals are blocked in every thread (construct this before starting
// any) and received by a dedicated thread with sigwait: a signal handler may
// not touch a stop_source. A second signal kills the engine and exits at once,
// for a user who doesn't want to wait for cleanup. Child processes start with the default
// signal state (see Process), so the engine still responds to SIGTERM.
//
// On Windows a console control handler does the same: Ctrl-C and Ctrl-Break
// count as SIGINT, closing the console window as SIGTERM. Windows runs the
// handler on a thread of its own, so it requests the stop directly.
class SignalStop {
public:
    SignalStop();
    ~SignalStop();

    SignalStop(const SignalStop&) = delete;
    SignalStop& operator=(const SignalStop&) = delete;

    std::stop_token token() const { return m_source.get_token(); }

    // The signal that requested the stop, or 0.
    int received() const { return m_signal.load(); }

private:
    // Records sig and requests the stop; a second signal exits at once.
    void deliver(int sig);

    std::stop_source m_source;
    std::atomic<int> m_signal { 0 };
#ifdef _WIN32
    static int __stdcall onConsoleEvent(unsigned long event);
#else
    std::atomic<bool> m_closing { false };
    sigset_t m_previous { };
    std::thread m_thread;
#endif
};

} // namespace maketex::cli
