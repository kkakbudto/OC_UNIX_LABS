#include "Event.hpp"

#include <utility>

Event::Event(std::uint64_t id, std::string payload, Action action)
    : id_(id),
      payload_(std::move(payload)),
      createdAt_(Clock::now()),
      action_(std::move(action)) {}

std::uint64_t Event::id() const noexcept {
    return id_;
}

const std::string& Event::payload() const noexcept {
    return payload_;
}

Event::Clock::time_point Event::createdAt() const noexcept {
    return createdAt_;
}

std::int64_t Event::lifetimeMicroseconds() const noexcept {
    const auto elapsed = Clock::now() - createdAt_;
    return std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
}

void Event::process() const {
    if (action_) {
        action_(*this);
    }
}
