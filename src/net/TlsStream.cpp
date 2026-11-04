#include "net/TlsStream.hpp"

#include <stdexcept>

#ifdef GMSL_HAS_TLS

#include <arpa/inet.h>
#include <fcntl.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <poll.h>

#include <csignal>
#include <mutex>

#include "core/Logger.hpp"

namespace gmsl::net {
namespace {

using Clock = std::chrono::steady_clock;

std::string opensslError(const std::string& what) {
    const unsigned long code = ERR_get_error();
    char text[256] = "unknown error";
    if (code != 0) ERR_error_string_n(code, text, sizeof(text));
    return what + ": " + text;
}

struct SslCtxDeleter {
    void operator()(SSL_CTX* ctx) const { SSL_CTX_free(ctx); }
};
struct SslDeleter {
    void operator()(SSL* ssl) const { SSL_free(ssl); }
};

/// One SSL object may not be used from two threads at once, while MQTT reads on
/// its I/O thread and publishes from others. So every SSL call takes the mutex,
/// the socket is non-blocking, and waiting (poll) happens outside the lock.
class TlsStream final : public IByteStream {
public:
    TlsStream(TcpSocket socket, std::unique_ptr<SSL_CTX, SslCtxDeleter> ctx, std::unique_ptr<SSL, SslDeleter> ssl)
        : socket_(std::move(socket)), ctx_(std::move(ctx)), ssl_(std::move(ssl)) {}

    bool valid() const override { return socket_.valid(); }

    void sendAll(const std::uint8_t* data, std::size_t size) override {
        const auto deadline = Clock::now() + std::chrono::seconds(10);
        std::size_t sent = 0;
        while (sent < size) {
            int error = SSL_ERROR_NONE;
            {
                std::lock_guard lock(mutex_);
                ERR_clear_error();
                const int n = SSL_write(ssl_.get(), data + sent, static_cast<int>(size - sent));
                if (n > 0) {
                    sent += static_cast<std::size_t>(n);
                    continue;
                }
                error = SSL_get_error(ssl_.get(), n);
            }
            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) throw std::runtime_error(opensslError("TLS send"));
            if (Clock::now() >= deadline) throw std::runtime_error("TLS send timed out");
            waitFor(error, std::chrono::milliseconds(200));
        }
    }

    RecvResult receive(std::uint8_t* buffer, std::size_t capacity, std::chrono::milliseconds timeout) override {
        const auto deadline = Clock::now() + timeout;
        for (;;) {
            int error = SSL_ERROR_NONE;
            {
                std::lock_guard lock(mutex_);
                ERR_clear_error();
                const int n = SSL_read(ssl_.get(), buffer, static_cast<int>(capacity));
                if (n > 0) return {RecvStatus::Data, static_cast<std::size_t>(n)};
                error = SSL_get_error(ssl_.get(), n);
            }
            if (error == SSL_ERROR_ZERO_RETURN) return {RecvStatus::Closed, 0};
            if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) return {RecvStatus::Error, 0};
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining.count() <= 0) return {RecvStatus::Timeout, 0};
            waitFor(error, remaining);
        }
    }

    void shutdown() override { socket_.shutdown(); }
    void close() override { socket_.close(); }

private:
    void waitFor(int sslError, std::chrono::milliseconds timeout) const {
        pollfd pfd{socket_.fd(), static_cast<short>(sslError == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0};
        ::poll(&pfd, 1, static_cast<int>(timeout.count()));
    }

    std::mutex mutex_;
    TcpSocket socket_;
    std::unique_ptr<SSL_CTX, SslCtxDeleter> ctx_;
    std::unique_ptr<SSL, SslDeleter> ssl_;
};

void configureHostCheck(SSL* ssl, const std::string& host) {
    in_addr v4{};
    in6_addr v6{};
    const bool isIp = inet_pton(AF_INET, host.c_str(), &v4) == 1 || inet_pton(AF_INET6, host.c_str(), &v6) == 1;
    if (isIp) {
        if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str()) != 1)
            throw std::runtime_error(opensslError("TLS peer IP"));
    } else {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"  // OpenSSL macro
        const long sni = SSL_set_tlsext_host_name(ssl, host.c_str());
#pragma GCC diagnostic pop
        if (sni != 1) throw std::runtime_error(opensslError("TLS SNI"));
        if (SSL_set1_host(ssl, host.c_str()) != 1) throw std::runtime_error(opensslError("TLS host name"));
    }
}

}  // namespace

bool tlsAvailable() { return true; }

std::unique_ptr<IByteStream> wrapTls(TcpSocket socket, const TlsOptions& options, const std::string& host,
                                     std::chrono::milliseconds timeout) {
    // OpenSSL writes with plain write(): a peer that vanished must not kill the process.
    std::signal(SIGPIPE, SIG_IGN);

    std::unique_ptr<SSL_CTX, SslCtxDeleter> ctx(SSL_CTX_new(TLS_client_method()));
    if (!ctx) throw std::runtime_error(opensslError("SSL_CTX_new"));
    SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
    SSL_CTX_set_mode(ctx.get(), SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);

    if (options.verifyPeer) {
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
        const int loaded = options.caFile.empty() ? SSL_CTX_set_default_verify_paths(ctx.get())
                                                  : SSL_CTX_load_verify_locations(ctx.get(), options.caFile.c_str(), nullptr);
        if (loaded != 1) throw std::runtime_error(opensslError("TLS CA file '" + options.caFile + "'"));
    } else {
        LOG_WARN("tls", "server certificate verification is DISABLED");
        SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_NONE, nullptr);
    }
    if (!options.certFile.empty()) {
        if (SSL_CTX_use_certificate_chain_file(ctx.get(), options.certFile.c_str()) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx.get(), options.keyFile.c_str(), SSL_FILETYPE_PEM) != 1)
            throw std::runtime_error(opensslError("TLS client certificate"));
    }

    std::unique_ptr<SSL, SslDeleter> ssl(SSL_new(ctx.get()));
    if (!ssl) throw std::runtime_error(opensslError("SSL_new"));
    if (options.verifyPeer) configureHostCheck(ssl.get(), host);

    const int flags = fcntl(socket.fd(), F_GETFL, 0);
    fcntl(socket.fd(), F_SETFL, flags | O_NONBLOCK);
    SSL_set_fd(ssl.get(), socket.fd());

    const auto deadline = Clock::now() + timeout;
    for (;;) {
        ERR_clear_error();
        const int rc = SSL_connect(ssl.get());
        if (rc == 1) break;
        const int error = SSL_get_error(ssl.get(), rc);
        if (error != SSL_ERROR_WANT_READ && error != SSL_ERROR_WANT_WRITE) {
            const long verify = SSL_get_verify_result(ssl.get());
            std::string message = opensslError("TLS handshake with " + host);
            if (verify != X509_V_OK) message += " (" + std::string(X509_verify_cert_error_string(verify)) + ")";
            throw std::runtime_error(message);
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        if (remaining.count() <= 0) throw std::runtime_error("TLS handshake timed out");
        pollfd pfd{socket.fd(), static_cast<short>(error == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT), 0};
        ::poll(&pfd, 1, static_cast<int>(remaining.count()));
    }
    return std::make_unique<TlsStream>(std::move(socket), std::move(ctx), std::move(ssl));
}

}  // namespace gmsl::net

#else  // !GMSL_HAS_TLS

namespace gmsl::net {

bool tlsAvailable() { return false; }

std::unique_ptr<IByteStream> wrapTls(TcpSocket, const TlsOptions&, const std::string&, std::chrono::milliseconds) {
    throw std::runtime_error("TLS requested, but this build has no TLS support (configure with -DGMSL_ENABLE_TLS=ON)");
}

}  // namespace gmsl::net

#endif
