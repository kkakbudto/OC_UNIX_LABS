#include "Monitor.hpp"

#include <system_error>

namespace {

void checkPthread(int rc, const char* context) {
    if (rc != 0) {
        throw std::system_error(rc, std::system_category(), context);
    }
}

}

Monitor::MutexGuard::MutexGuard(pthread_mutex_t& mutex) : mutex_(mutex) {
    checkPthread(pthread_mutex_lock(&mutex_), "pthread_mutex_lock");
}

Monitor::MutexGuard::~MutexGuard() {
    pthread_mutex_unlock(&mutex_);
}

Monitor::Monitor() {
    checkPthread(pthread_mutex_init(&mutex_, nullptr), "pthread_mutex_init");
    const int condRc = pthread_cond_init(&condition_, nullptr);
    if (condRc != 0) {
        pthread_mutex_destroy(&mutex_);
        checkPthread(condRc, "pthread_cond_init");
    }
}

Monitor::~Monitor() {
    pthread_cond_destroy(&condition_);
    pthread_mutex_destroy(&mutex_);
}

bool Monitor::provide(void* data, const Callback& onProvided) {
    MutexGuard lock(mutex_);

    if (stopping_ || ready_) {
        return false;
    }

    data_ = data;
    ready_ = true;

    try {
        if (onProvided) {
            onProvided(data_);
        }
        checkPthread(pthread_cond_signal(&condition_), "pthread_cond_signal");
    } catch (...) {
        data_ = nullptr;
        ready_ = false;
        throw;
    }

    return true;
}

bool Monitor::consume(const Callback& onConsumed) {
    MutexGuard lock(mutex_);

    while (!ready_ && !stopping_) {
        checkPthread(pthread_cond_wait(&condition_, &mutex_), "pthread_cond_wait");
    }

    if (!ready_) {
        return false;
    }

    void* received = data_;
    data_ = nullptr;
    ready_ = false;

    if (onConsumed) {
        onConsumed(received);
    }

    return true;
}

void Monitor::stop() {
    MutexGuard lock(mutex_);
    stopping_ = true;
    checkPthread(pthread_cond_broadcast(&condition_), "pthread_cond_broadcast");
}

bool Monitor::isStopping() const {
    MutexGuard lock(mutex_);
    return stopping_;
}

bool Monitor::isReady() const {
    MutexGuard lock(mutex_);
    return ready_;
}
