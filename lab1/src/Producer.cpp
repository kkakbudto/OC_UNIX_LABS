#include "Producer.hpp"
#include "Event.hpp"

#include <memory>
#include <string>
#include <thread>
#include <utility>

Producer::Producer(Monitor& monitor,
                   std::size_t maxEvents,
                   std::chrono::milliseconds interval,
                   std::ostream& output,
                   StopPredicate externalStop)
    : monitor_(monitor),
      maxEvents_(maxEvents),
      interval_(interval),
      output_(output),
      externalStop_(std::move(externalStop)) {}

void* Producer::threadEntry(void* arg) {
    auto* producer = static_cast<Producer*>(arg);
    producer->run();
    return nullptr;
}

std::uint64_t Producer::producedCount() const noexcept {
    return producedCount_.load();
}

bool Producer::shouldStop() const {
    return (externalStop_ && externalStop_()) || monitor_.isStopping();
}

void Producer::sleepInterruptible(std::chrono::milliseconds duration) const {
    const auto deadline = std::chrono::steady_clock::now() + duration;
    constexpr auto kSlice = std::chrono::milliseconds(100);
    while (!shouldStop()) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        std::this_thread::sleep_for((remaining < kSlice) ? remaining : kSlice);
    }
}

void Producer::run() {
    std::uint64_t sequence = 0;

    while (!shouldStop() && (maxEvents_ == 0 || sequence < maxEvents_)) {
        sleepInterruptible(interval_);
        if (shouldStop()) {
            break;
        }

        ++sequence;
        auto event = std::make_unique<Event>(
            sequence,
            "Событие #" + std::to_string(sequence),
            [](const Event&) {
            });

        while (!shouldStop()) {
            const bool accepted = monitor_.provide(event.get(), [this](void* raw) {
                const auto* ev = static_cast<const Event*>(raw);
                output_ << "[Поставщик] Отправлено событие #" << ev->id()
                        << " (ptr=" << ev
                        << ", payload=\"" << ev->payload() << "\")"
                        << std::endl;
            });

            if (accepted) {
                event.release();
                producedCount_.fetch_add(1);
                break;
            }

            sleepInterruptible(std::chrono::milliseconds(10));
        }
    }

    monitor_.stop();
}
