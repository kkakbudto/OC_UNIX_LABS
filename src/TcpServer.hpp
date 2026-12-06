#pragma once

#include "SignalHandler.hpp"
#include "UniqueFd.hpp"

#include <cstdint>
#include <iosfwd>

class TcpServer {
public:
    TcpServer(std::uint16_t port, std::ostream& out);
    ~TcpServer();

    TcpServer(const TcpServer&) = delete;
    TcpServer& operator=(const TcpServer&) = delete;
    TcpServer(TcpServer&&) = delete;
    TcpServer& operator=(TcpServer&&) = delete;

    std::uint16_t port() const noexcept;

    void run(SignalHandler& signals);

    void close() noexcept;

private:
    void handleNewConnection();
    void handleClientData();

    std::uint16_t port_{0};
    std::ostream& out_;
    UniqueFd serverFd_;
    UniqueFd clientFd_;
};
