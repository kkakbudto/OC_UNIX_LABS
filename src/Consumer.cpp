#include "Consumer.hpp"
#include "Event.hpp"

#include <memory>

Consumer::Consumer(Monitor& monitor, std::ostream& output)
    : monitor_(monitor), output_(output) {}

void* Consumer::threadEntry(void* arg) {
    auto* consumer = static_cast<Consumer*>(arg);
    consumer->run();
    return nullptr;
}

std::uint64_t Consumer::consumedCount() const noexcept {
    return consumedCount_.load();
}

void Consumer::run() {
    while (monitor_.consume([this](void* raw) {
        std::unique_ptr<Event> event(static_cast<Event*>(raw));
        if (!event) {
            return;
        }

        output_ << "[Потребитель] Обработано событие #" << event->id()
                << " (ptr=" << event.get()
                << ", payload=\"" << event->payload() << "\""
                << ", lifetime=" << event->lifetimeMicroseconds() << " мкс)"
                << std::endl;

        event->process();
        consumedCount_.fetch_add(1);
    })) {
    }
}
