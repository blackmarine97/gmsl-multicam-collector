#include "net/TcpSocket.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>

namespace gmsl::net {
namespace {
std::runtime_error sysError(const std::string& what) { return std::runtime_error(what + ": " + std::strerror(errno)); }

int toMs(std::chrono::milliseconds d) { return static_cast<int>(d.count()); }

/// Non-blocking connect with timeout, then back to blocking mode.
bool connectWithTimeout(int fd, const sockaddr* addr, socklen_t len, std::chrono::milliseconds timeout) {
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = ::connect(fd, addr, len);
    if (rc != 0 && errno != EINPROGRESS) return false;
    if (rc != 0) {
        pollfd pfd{fd, POLLOUT, 0};
        if (::poll(&pfd, 1, toMs(timeout)) <= 0) return false;
        int err = 0;
        socklen_t errLen = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errLen) != 0 || err != 0) return false;
    }
    fcntl(fd, F_SETFL, flags);
    return true;
}
}  // namespace

TcpSocket::~TcpSocket() { close(); }

TcpSocket::TcpSocket(TcpSocket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

TcpSocket TcpSocket::connect(const std::string& host, std::uint16_t port, std::chrono::milliseconds timeout) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string portStr = std::to_string(port);
    if (const int rc = ::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &result); rc != 0)
        throw std::runtime_error("resolve " + host + ": " + gai_strerror(rc));

    for (addrinfo* ai = result; ai; ai = ai->ai_next) {
        const int fd = ::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        if (connectWithTimeout(fd, ai->ai_addr, ai->ai_addrlen, timeout)) {
            ::freeaddrinfo(result);
            const int one = 1;
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
            TcpSocket socket(fd);
            socket.setSendTimeout(kDefaultSendTimeout);
            return socket;
        }
        ::close(fd);
    }
    ::freeaddrinfo(result);
    throw std::runtime_error("connect " + host + ":" + portStr + " failed");
}

void TcpSocket::sendAll(const std::uint8_t* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t n = ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            // SO_SNDTIMEO expired: the peer stopped reading (host gone, NAT entry dropped).
            if (errno == EAGAIN || errno == EWOULDBLOCK) throw std::runtime_error("send timed out");
            throw sysError("send");
        }
        sent += static_cast<std::size_t>(n);
    }
}

TcpSocket::RecvResult TcpSocket::receive(std::uint8_t* buffer, std::size_t capacity, std::chrono::milliseconds timeout) {
    pollfd pfd{fd_, POLLIN, 0};
    const int rc = ::poll(&pfd, 1, toMs(timeout));
    if (rc == 0) return {RecvStatus::Timeout, 0};
    if (rc < 0) return {errno == EINTR ? RecvStatus::Timeout : RecvStatus::Error, 0};
    const ssize_t n = ::recv(fd_, buffer, capacity, 0);
    if (n == 0) return {RecvStatus::Closed, 0};
    if (n < 0) return {errno == EINTR ? RecvStatus::Timeout : RecvStatus::Error, 0};
    return {RecvStatus::Data, static_cast<std::size_t>(n)};
}

void TcpSocket::setSendTimeout(std::chrono::milliseconds timeout) {
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(timeout.count() / 1000);
    tv.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
    if (fd_ >= 0) setsockopt(fd_, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void TcpSocket::shutdown() {
    if (fd_ >= 0) ::shutdown(fd_, SHUT_RDWR);
}

void TcpSocket::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

TcpListener::TcpListener(std::uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd_ < 0) throw sysError("socket");
    const int one = 1;
    setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) throw sysError("bind");
    if (::listen(fd_, 8) != 0) throw sysError("listen");
    socklen_t len = sizeof(addr);
    getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
}

TcpListener::~TcpListener() { close(); }

std::optional<TcpSocket> TcpListener::accept(std::chrono::milliseconds timeout) {
    pollfd pfd{fd_, POLLIN, 0};
    if (::poll(&pfd, 1, toMs(timeout)) <= 0) return std::nullopt;
    const int fd = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (fd < 0) return std::nullopt;
    return TcpSocket(fd);
}

void TcpListener::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

}  // namespace gmsl::net
