#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "net/ByteStream.hpp"

namespace gmsl::net {

/// RAII POSIX TCP socket (move-only).
class TcpSocket final : public IByteStream {
public:
    TcpSocket() = default;
    explicit TcpSocket(int fd) : fd_(fd) {}
    ~TcpSocket() override;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;
    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;

    /// A send that makes no progress for this long throws, so a peer that vanished
    /// without a reset cannot block the sender until TCP gives up (many minutes).
    /// Same limit as TLS sends.
    static constexpr std::chrono::milliseconds kDefaultSendTimeout{10000};

    /// Throws std::runtime_error on failure. The socket gets kDefaultSendTimeout.
    static TcpSocket connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout);

    bool valid() const override { return fd_ >= 0; }
    void sendAll(const std::uint8_t* data, std::size_t size) override;
    void setSendTimeout(std::chrono::milliseconds timeout);
    RecvResult receive(std::uint8_t* buffer, std::size_t capacity, std::chrono::milliseconds timeout) override;
    void shutdown() override;
    void close() override;
    /// For layering TLS on top of the connection.
    int fd() const { return fd_; }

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
