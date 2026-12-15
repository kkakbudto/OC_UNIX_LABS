#pragma once

#include <functional>
#include <pthread.h>

class Monitor {
public:
    using Callback = std::function<void(void*)>;

    Monitor();
    ~Monitor();

    Monitor(const Monitor&) = delete;
    Monitor& operator=(const Monitor&) = delete;
    Monitor(Monitor&&) = delete;
    Monitor& operator=(Monitor&&) = delete;

    bool provide(void* data, const Callback& onProvided = {});

    bool consume(const Callback& onConsumed = {});

    void stop();

    bool isStopping() const;
    bool isReady() const;

private:
    class MutexGuard {
    public:
        explicit MutexGuard(pthread_mutex_t& mutex);
        ~MutexGuard();

        MutexGuard(const MutexGuard&) = delete;
        MutexGuard& operator=(const MutexGuard&) = delete;

    private:
        pthread_mutex_t& mutex_;
    };

    mutable pthread_mutex_t mutex_{};
    pthread_cond_t condition_{};
    bool ready_{false};
    bool stopping_{false};
    void* data_{nullptr};
};
