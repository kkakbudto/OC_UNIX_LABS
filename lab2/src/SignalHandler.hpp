#pragma once

#include <csignal>
#include <signal.h>

class SignalHandler {
public:
    SignalHandler();
    ~SignalHandler();

    SignalHandler(const SignalHandler&) = delete;
    SignalHandler& operator=(const SignalHandler&) = delete;
    SignalHandler(SignalHandler&&) = delete;
    SignalHandler& operator=(SignalHandler&&) = delete;

    const sigset_t& waitMask() const noexcept;

    bool consumeSighup() noexcept;

    bool isStopRequested() const noexcept;

    void restore() noexcept;

private:
    sigset_t originalMask_{};
    sigset_t waitMask_{};
    struct sigaction oldSighupAction_{};
    struct sigaction oldSigintAction_{};
    struct sigaction oldSigtermAction_{};
    bool maskBlocked_{false};
    bool sighupRegistered_{false};
    bool sigintRegistered_{false};
    bool sigtermRegistered_{false};
};
