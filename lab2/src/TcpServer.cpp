#include "TcpServer.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <ostream>
#include <stdexcept>
#include <string>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace {

constexpr int kListenBacklog = 16;

[[noreturn]] void throwErrno(const char* context, int err = errno) {
    throw std::system_error(err, std::system_category(), context);
}

void setNonBlocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags == -1) {
        throwErrno("fcntl(F_GETFL)");
    }
    if (::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
        throwErrno("fcntl(F_SETFL, O_NONBLOCK)");
    }
}

std::string formatAddress(const struct sockaddr_in& addr) {
    char ipBuffer[INET_ADDRSTRLEN]{};
    const char* converted = ::inet_ntop(AF_INET, &addr.sin_addr, ipBuffer, sizeof(ipBuffer));
    const std::uint16_t remotePort = ntohs(addr.sin_port);
    if (converted == nullptr) {
        return "unknown:" + std::to_string(remotePort);
    }
    return std::string(converted) + ":" + std::to_string(remotePort);
}

}

TcpServer::TcpServer(std::uint16_t port, std::ostream& out) : port_(port), out_(out) {
    UniqueFd server(::socket(AF_INET, SOCK_STREAM, 0));
    if (!server.isValid()) {
        throwErrno("socket");
    }

    if (server.get() >= FD_SETSIZE) {
        throw std::runtime_error("Дескриптор серверного сокета превышает FD_SETSIZE");
    }

    const int reuse = 1;
    if (::setsockopt(server.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)) == -1) {
        throwErrno("setsockopt(SO_REUSEADDR)");
    }

    setNonBlocking(server.get());

    struct sockaddr_in address{};
    std::memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port_);

    if (::bind(server.get(), reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) == -1) {
        throwErrno("bind");
    }

    if (::listen(server.get(), kListenBacklog) == -1) {
        throwErrno("listen");
    }

    serverFd_ = std::move(server);
}

TcpServer::~TcpServer() {
    close();
}

std::uint16_t TcpServer::port() const noexcept {
    return port_;
}

void TcpServer::close() noexcept {
    clientFd_.reset();
    serverFd_.reset();
}

void TcpServer::run(SignalHandler& signals) {
    out_ << "Сервер запущен (PID: " << ::getpid()
         << "), прослушивание TCP-порта " << port_ << std::endl;
    out_ << "Для проверки сигнала выполните: kill -HUP " << ::getpid() << std::endl;
    out_ << "Для завершения работы нажмите Ctrl+C (SIGINT) или отправьте SIGTERM." << std::endl;

    while (!signals.isStopRequested()) {
        if (signals.consumeSighup()) {
            out_ << "[Сигнал] Получен сигнал SIGHUP." << std::endl;
        }

        fd_set readFds;
        FD_ZERO(&readFds);
        FD_SET(serverFd_.get(), &readFds);

        const int activeClientFd = clientFd_.get();
        int maxFd = serverFd_.get();
        if (activeClientFd >= 0) {
            FD_SET(activeClientFd, &readFds);
            maxFd = std::max(maxFd, activeClientFd);
        }

        const int ready = ::pselect(
            maxFd + 1,
            &readFds,
            nullptr,
            nullptr,
            nullptr,
            &signals.waitMask()
        );
        const int pselectErrno = errno;

        if (signals.isStopRequested()) {
            out_ << "\n[Сигнал] Получен сигнал завершения работы." << std::endl;
            break;
        }

        if (signals.consumeSighup()) {
            out_ << "[Сигнал] Получен сигнал SIGHUP." << std::endl;
        }

        if (ready == -1) {
            if (pselectErrno == EINTR) {
                continue;
            }
            throwErrno("pselect", pselectErrno);
        }

        if (ready > 0) {
            if (FD_ISSET(serverFd_.get(), &readFds)) {
                handleNewConnection();
            }

            if (activeClientFd >= 0 && FD_ISSET(activeClientFd, &readFds)) {
                handleClientData();
            }
        }
    }
}

void TcpServer::handleNewConnection() {
    struct sockaddr_in clientAddr{};
    socklen_t addrLen = sizeof(clientAddr);

    const int acceptedFd = ::accept(
        serverFd_.get(),
        reinterpret_cast<struct sockaddr*>(&clientAddr),
        &addrLen
    );

    if (acceptedFd == -1) {
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK ||
            errno == ECONNABORTED || errno == ECONNRESET || errno == EPROTO) {
            return;
        }
        throwErrno("accept");
    }

    UniqueFd newClient(acceptedFd);
    const std::string endpoint = formatAddress(clientAddr);
    out_ << "[Подключение] Новое соединение от " << endpoint
         << " (fd=" << newClient.get() << ")." << std::endl;

    if (clientFd_.isValid()) {
        out_ << "[Подключение] Активное соединение уже существует (fd=" << clientFd_.get()
             << "), новое соединение (fd=" << newClient.get() << ") немедленно закрыто."
             << std::endl;
        newClient.reset();
        return;
    }

    if (newClient.get() >= FD_SETSIZE) {
        out_ << "[Ошибка] Дескриптор нового клиента (fd=" << newClient.get()
             << ") превышает FD_SETSIZE (" << FD_SETSIZE << "), соединение закрыто."
             << std::endl;
        newClient.reset();
        return;
    }

    try {
        setNonBlocking(newClient.get());
    } catch (const std::exception& ex) {
        out_ << "[Ошибка] Не удалось настроить клиентский сокет (fd=" << newClient.get()
             << "): " << ex.what() << ". Соединение закрыто." << std::endl;
        newClient.reset();
        return;
    }

    clientFd_ = std::move(newClient);
    out_ << "[Подключение] Соединение (fd=" << clientFd_.get()
         << ") оставлено открытым." << std::endl;
}

void TcpServer::handleClientData() {
    std::array<char, 4096> buffer{};
    const ssize_t received = ::recv(clientFd_.get(), buffer.data(), buffer.size(), 0);

    if (received > 0) {
        out_ << "[Данные] Получено " << received
             << " байт от клиента (fd=" << clientFd_.get() << ")." << std::endl;
        return;
    }

    if (received == 0) {
        out_ << "[Отключение] Клиент (fd=" << clientFd_.get()
             << ") закрыл соединение." << std::endl;
        clientFd_.reset();
        return;
    }

    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        return;
    }

    out_ << "[Ошибка] Ошибка чтения из клиентского сокета (fd=" << clientFd_.get()
         << "): " << std::strerror(errno) << ". Соединение закрыто." << std::endl;
    clientFd_.reset();
}
