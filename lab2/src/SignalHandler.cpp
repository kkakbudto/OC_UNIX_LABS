#include "SignalHandler.hpp"

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>

namespace {

volatile std::sig_atomic_t g_wasSighup = 0;
volatile std::sig_atomic_t g_stopRequested = 0;

}

extern "C" {

using SignalCallback = void (*)(int);

static void handleSighup(int) {
    g_wasSighup = 1;
}

static void handleStopSignal(int) {
    g_stopRequested = 1;
}

}

namespace {

[[noreturn]] void throwErrno(const char* context, int err = errno) {
    throw std::system_error(err, std::system_category(), context);
}

void registerSignal(int signum, SignalCallback handler, const sigset_t& handlerMask,
                    struct sigaction& oldAction, bool& registeredFlag) {
    struct sigaction action{};
    std::memset(&action, 0, sizeof(action));
    action.sa_handler = handler;
    action.sa_mask = handlerMask;
    action.sa_flags = 0;

    if (::sigaction(signum, &action, &oldAction) == -1) {
        throwErrno("sigaction");
    }
    registeredFlag = true;
}

}

SignalHandler::SignalHandler() {
    g_wasSighup = 0;
    g_stopRequested = 0;

    sigset_t blockedMask{};
    if (::sigemptyset(&blockedMask) == -1 ||
        ::sigaddset(&blockedMask, SIGHUP) == -1 ||
        ::sigaddset(&blockedMask, SIGINT) == -1 ||
        ::sigaddset(&blockedMask, SIGTERM) == -1) {
        throwErrno("sigset manipulation");
    }

    if (::sigprocmask(SIG_BLOCK, &blockedMask, &originalMask_) == -1) {
        throwErrno("sigprocmask(SIG_BLOCK)");
    }
    maskBlocked_ = true;

    waitMask_ = originalMask_;
    if (::sigdelset(&waitMask_, SIGHUP) == -1 ||
        ::sigdelset(&waitMask_, SIGINT) == -1 ||
        ::sigdelset(&waitMask_, SIGTERM) == -1) {
        const int savedErrno = errno;
        restore();
        throwErrno("sigdelset", savedErrno);
    }

    try {
        registerSignal(SIGHUP, &handleSighup, blockedMask, oldSighupAction_, sighupRegistered_);
        registerSignal(SIGINT, &handleStopSignal, blockedMask, oldSigintAction_, sigintRegistered_);
        registerSignal(SIGTERM, &handleStopSignal, blockedMask, oldSigtermAction_, sigtermRegistered_);
    } catch (...) {
        restore();
        throw;
    }
}

SignalHandler::~SignalHandler() {
    restore();
}

const sigset_t& SignalHandler::waitMask() const noexcept {
    return waitMask_;
}

bool SignalHandler::consumeSighup() noexcept {
    if (g_wasSighup != 0) {
        g_wasSighup = 0;
        return true;
    }
    return false;
}

bool SignalHandler::isStopRequested() const noexcept {
    return g_stopRequested != 0;
}

void SignalHandler::restore() noexcept {
    if (sigtermRegistered_) {
        ::sigaction(SIGTERM, &oldSigtermAction_, nullptr);
        sigtermRegistered_ = false;
    }
    if (sigintRegistered_) {
        ::sigaction(SIGINT, &oldSigintAction_, nullptr);
        sigintRegistered_ = false;
    }
    if (sighupRegistered_) {
        ::sigaction(SIGHUP, &oldSighupAction_, nullptr);
        sighupRegistered_ = false;
    }
    if (maskBlocked_) {
        ::sigprocmask(SIG_SETMASK, &originalMask_, nullptr);
        maskBlocked_ = false;
    }
}
