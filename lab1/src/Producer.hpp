#pragma once

#include "Monitor.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ostream>

class Producer {
public:
    using StopPredicate = std::function<bool()>;

    Producer(Monitor& monitor,
             std::size_t maxEvents,
             std::chrono::milliseconds interval,
             std::ostream& output,
             StopPredicate externalStop = {});

    void run();

    static void* threadEntry(void* arg);

    std::uint64_t producedCount() const noexcept;

private:
    bool shouldStop() const;
    void sleepInterruptible(std::chrono::milliseconds duration) const;

    Monitor& monitor_;
    std::size_t maxEvents_;
    std::chrono::milliseconds interval_;
    std::ostream& output_;
    StopPredicate externalStop_;
    std::atomic<std::uint64_t> producedCount_{0};
};
