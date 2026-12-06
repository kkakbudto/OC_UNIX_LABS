#include "SignalHandler.hpp"
#include "TcpServer.hpp"

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

constexpr std::uint16_t kDefaultPort = 8080;

void printUsage(const char* programName) {
    std::cout << "Использование: " << programName << " [порт]\n"
              << "  порт         TCP-порт для прослушивания (1..65535, по умолчанию: "
              << kDefaultPort << ").\n"
              << "  -h, --help   Показать эту справку и завершить работу.\n";
}

bool parseArgs(int argc, char* argv[], std::uint16_t& port) {
    port = kDefaultPort;
    if (argc <= 1) {
        return true;
    }

    const std::string arg(argv[1]);
    if (arg == "-h" || arg == "--help") {
        printUsage(argv[0]);
        return false;
    }

    if (argc > 2) {
        throw std::invalid_argument("Слишком много аргументов командной строки");
    }

    if (arg.empty()) {
        throw std::invalid_argument("Пустой номер порта");
    }

    for (unsigned char ch : arg) {
        if (!std::isdigit(ch)) {
            throw std::invalid_argument("Некорректный номер порта: " + arg);
        }
    }

    errno = 0;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(arg.c_str(), &end, 10);
    if (errno == ERANGE || end == arg.c_str() || *end != '\0' ||
        parsed == 0 || parsed > std::numeric_limits<std::uint16_t>::max()) {
        throw std::invalid_argument("Порт должен быть в диапазоне 1..65535: " + arg);
    }

    port = static_cast<std::uint16_t>(parsed);
    return true;
}

}

int main(int argc, char* argv[]) {
    std::uint16_t port = kDefaultPort;
    try {
        if (!parseArgs(argc, argv, port)) {
            return 0;
        }
    } catch (const std::exception& ex) {
        std::cerr << "Ошибка аргументов: " << ex.what() << std::endl;
        printUsage(argv[0]);
        return 1;
    }

    try {
        std::cout << "=== TCP-сервер с обработкой сигналов (pselect) ===" << std::endl;

        SignalHandler signals;
        TcpServer server(port, std::cout);

        server.run(signals);

        server.close();
        signals.restore();

        std::cout << "=== Сервер завершил работу корректно ===" << std::endl;
    } catch (const std::exception& ex) {
        std::cerr << "Критическая ошибка: " << ex.what() << std::endl;
        return 1;
    }

    return 0;
}
