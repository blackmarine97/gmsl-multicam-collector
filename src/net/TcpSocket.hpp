#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace gmsl::net {

/// RAII POSIX TCP socket (move-only).
class TcpSocket {
public:
    TcpSocket() = default;
    explicit TcpSocket(int fd) : fd_(fd) {}
    ~TcpSocket();
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;
    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;

    /// Throws std::runtime_error on failure.
    static TcpSocket connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout);

    bool valid() const { return fd_ >= 0; }
    /// Sends everything or throws.
    void sendAll(const std::uint8_t* data, std::size_t size);

    enum class RecvStatus { Data, Timeout, Closed, Error };
    struct RecvResult {
        RecvStatus status;
        std::size_t bytes;
    };
    RecvResult receive(std::uint8_t* buffer, std::size_t capacity, std::chrono::milliseconds timeout);

    /// Unblocks a receive() in another thread (it then returns Closed).
    void shutdown();
    void close();

private:
    int fd_{-1};
};

/// Listening socket, used by test brokers/servers.
class TcpListener {
public:
    /// Binds 127.0.0.1:port (0 = ephemeral).
    explicit TcpListener(std::uint16_t port = 0);
    ~TcpListener();
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    std::uint16_t port() const { return port_; }
    std::optional<TcpSocket> accept(std::chrono::milliseconds timeout);
    void close();

private:
    int fd_{-1};
    std::uint16_t port_{0};
};

}  // namespace gmsl::net
