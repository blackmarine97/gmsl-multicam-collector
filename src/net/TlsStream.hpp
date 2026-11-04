#pragma once

#include <chrono>
#include <memory>
#include <string>

#include "net/TcpSocket.hpp"

namespace gmsl::net {

struct TlsOptions {
    std::string caFile;    // empty = the system's trust store
    std::string certFile;  // client certificate (optional, for mutual TLS)
    std::string keyFile;
    bool verifyPeer{true};  // false only for test setups: disables all server authentication
};

/// True when built with -DGMSL_ENABLE_TLS=ON.
bool tlsAvailable();

/// Performs the TLS handshake on a connected socket (verifying certificate and
/// host name) and returns the secured stream. Throws std::runtime_error on failure,
/// or always when built without TLS.
std::unique_ptr<IByteStream> wrapTls(TcpSocket socket, const TlsOptions& options, const std::string& host,
                                     std::chrono::milliseconds timeout);

}  // namespace gmsl::net
