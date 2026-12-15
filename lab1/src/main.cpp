#include "Consumer.hpp"
#include "Monitor.hpp"
#include "Producer.hpp"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <pthread.h>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace {

volatile std::sig_atomic_t g_stopRequested = 0;

void handleSigint(int) {
    g_stopRequested = 1;
}

bool isStopRequested() {
    return g_stopRequested != 0;
}

double getProcessCpuMilliseconds() {
#ifdef _WIN32
    FILETIME createTime{}, exitTime{}, kernelTime{}, userTime{};
    if (!GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelTime, &userTime)) {
        return 0.0;
    }
    auto toMs = [](const FILETIME& ft) -> double {
        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        return static_cast<double>(uli.QuadPart) / 10000.0;
    };
    return toMs(kernelTime) + toMs(userTime);
#else
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return 0.0;
    }
    const double userMs = static_cast<double>(usage.ru_utime.tv_sec) * 1000.0
        + static_cast<double>(usage.ru_utime.tv_usec) / 1000.0;
    const double sysMs = static_cast<double>(usage.ru_stime.tv_sec) * 1000.0
        + static_cast<double>(usage.ru_stime.tv_usec) / 1000.0;
    return userMs + sysMs;
#endif
}

void printUsage(const char* programName) {
    std::cout << "Использование: " << programName << " [количество_событий]\n"
              << "  количество_событий  Число событий для генерации (по умолчанию: 10).\n"
              << "                      Укажите 0 для бесконечной работы до Ctrl+C.\n";
}

bool parseArgs(int argc, char* argv[], std::size_t& maxEvents) {
    maxEvents = 10;
    if (argc <= 1) {
        return true;
    }

    const std::string arg(argv[1]);
    if (arg == "-h" || arg == "--help") {
        printUsage(argv[0]);
        return false;
    }

    if (arg.empty()) {
        throw std::invalid_argument("Некорректное число событий: " + arg);
    }

    for (unsigned char ch : arg) {
        if (!std::isdigit(ch)) {
            throw std::invalid_argument("Некорректное число событий: " + arg);
        }
    }

    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(arg.c_str(), &end, 10);
    if (errno == ERANGE || end == arg.c_str() || *end != '\0' ||
        parsed > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("Некорректное число событий: " + arg);
    }

    maxEvents = static_cast<std::size_t>(parsed);
    return true;
}

}

int main(int argc, char* argv[]) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    std::size_t maxEvents = 10;
    try {
        if (!parseArgs(argc, argv, maxEvents)) {
            return 0;
        }
    } catch (const std::exception& ex) {
        std::cerr << "Ошибка аргументов: " << ex.what() << std::endl;
        printUsage(argv[0]);
        return 1;
    }

    std::signal(SIGINT, handleSigint);

    std::cout << "=== Монитор (pthread_mutex_t + pthread_cond_t) ===" << std::endl;
    if (maxEvents == 0) {
        std::cout << "Режим: непрерывный (нажмите Ctrl+C для завершения)" << std::endl;
    } else {
        std::cout << "Режим: " << maxEvents << " событий с интервалом 1 сек (или Ctrl+C)" << std::endl;
    }

    const auto wallStart = std::chrono::steady_clock::now();
    const double cpuStartMs = getProcessCpuMilliseconds();

    try {
        Monitor monitor;
        Producer producer(monitor, maxEvents, std::chrono::seconds(1), std::cout, isStopRequested);
        Consumer consumer(monitor, std::cout);

        pthread_t consumerThread{};
        pthread_t producerThread{};

        if (pthread_create(&consumerThread, nullptr, &Consumer::threadEntry, &consumer) != 0) {
            throw std::runtime_error("Не удалось создать поток-потребитель");
        }
        if (pthread_create(&producerThread, nullptr, &Producer::threadEntry, &producer) != 0) {
            monitor.stop();
            pthread_join(consumerThread, nullptr);
            throw std::runtime_error("Не удалось создать поток-поставщик");
        }

        pthread_join(producerThread, nullptr);
        pthread_join(consumerThread, nullptr);

        const auto wallEnd = std::chrono::steady_clock::now();
        const double cpuEndMs = getProcessCpuMilliseconds();
        const double wallMs = static_cast<double>(
            std::chrono::duration_cast<std::chrono::milliseconds>(wallEnd - wallStart).count());
        const double cpuUsedMs = cpuEndMs - cpuStartMs;
        const double cpuPercent = (wallMs > 0.0) ? (cpuUsedMs / wallMs) * 100.0 : 0.0;

        std::cout << "=== Работа завершена корректно ===" << std::endl;
        std::cout << "Отправлено: " << producer.producedCount()
                  << ", обработано: " << consumer.consumedCount() << std::endl;
        std::cout << std::fixed << std::setprecision(2)
                  << "Реальное время: " << (wallMs / 1000.0) << " с, "
                  << "процессорное время: " << cpuUsedMs << " мс ("
                  << cpuPercent << "% CPU)" << std::endl;
    } catch (const std::exception& ex) {
        std::cerr << "Критическая ошибка: " << ex.what() << std::endl;
        return 1;
    }

    return 0;
}
