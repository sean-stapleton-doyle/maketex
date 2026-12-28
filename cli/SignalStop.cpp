#include "SignalStop.h"

#include "maketex/Process.h"

#include <cstdlib>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

namespace maketex::cli {

void SignalStop::deliver(int sig)
{
    if (m_signal.exchange(sig) != 0) {
        // The second signal: stop waiting. The engine has a process group
        // of its own, so the terminal's Ctrl-C doesn't reach it.
        Process::endAll();
        std::_Exit(128 + sig);
    }
    m_source.request_stop();
}

#ifdef _WIN32

namespace {

    // The console handler is process-wide and takes no context.
    std::atomic<SignalStop*> g_active { nullptr };

} // namespace

int __stdcall SignalStop::onConsoleEvent(unsigned long event)
{
    SignalStop* self = g_active.load();
    if (!self)
        return FALSE;
    switch (event) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
        self->deliver(SIGINT);
        return TRUE;
    case CTRL_CLOSE_EVENT:
        // Windows ends the process once this returns; the stop request
        // lets the running build stop its tool first.
        self->deliver(SIGTERM);
        return TRUE;
    default:
        return FALSE;
    }
}

SignalStop::SignalStop()
{
    g_active = this;
    ::SetConsoleCtrlHandler(&SignalStop::onConsoleEvent, TRUE);
}

SignalStop::~SignalStop()
{
    ::SetConsoleCtrlHandler(&SignalStop::onConsoleEvent, FALSE);
    g_active = nullptr;
}

#else

namespace {

    sigset_t handledSignals()
    {
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGINT);
        sigaddset(&set, SIGTERM);
        sigaddset(&set, SIGHUP);
        sigaddset(&set, SIGQUIT); // Ctrl-backslash
        sigaddset(&set, SIGUSR1); // our own wake-up, to shut the thread down
        return set;
    }

} // namespace

SignalStop::SignalStop()
{
    auto set = handledSignals();
    ::pthread_sigmask(SIG_BLOCK, &set, &m_previous);
    m_thread = std::thread([this, set] {
        while (true) {
            int sig = 0;
            if (::sigwait(&set, &sig) != 0)
                continue;
            if (sig == SIGUSR1) {
                if (m_closing)
                    return;
                continue;
            }
            deliver(sig);
        }
    });
}

SignalStop::~SignalStop()
{
    m_closing = true;
    ::pthread_kill(m_thread.native_handle(), SIGUSR1);
    m_thread.join();
    ::pthread_sigmask(SIG_SETMASK, &m_previous, nullptr);
}

#endif

} // namespace maketex::cli
