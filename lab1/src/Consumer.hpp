#pragma once

#include "Monitor.hpp"

#include <atomic>
#include <cstdint>
#include <ostream>

class Consumer {
public:
    Consumer(Monitor& monitor, std::ostream& output);

    void run();

    static void* threadEntry(void* arg);

    std::uint64_t consumedCount() const noexcept;

private:
    Monitor& monitor_;
    std::ostream& output_;
    std::atomic<std::uint64_t> consumedCount_{0};
};
