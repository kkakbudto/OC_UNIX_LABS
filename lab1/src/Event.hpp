#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>

class Event {
public:
    using Clock = std::chrono::steady_clock;
    using Action = std::function<void(const Event&)>;

    Event(std::uint64_t id, std::string payload, Action action = {});
    ~Event() = default;

    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
    Event(Event&&) = delete;
    Event& operator=(Event&&) = delete;

    std::uint64_t id() const noexcept;
    const std::string& payload() const noexcept;
    Clock::time_point createdAt() const noexcept;

    std::int64_t lifetimeMicroseconds() const noexcept;

    void process() const;

private:
    std::uint64_t id_;
    std::string payload_;
    Clock::time_point createdAt_;
    Action action_;
};
