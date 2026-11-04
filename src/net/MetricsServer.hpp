#pragma once

#include <memory>
#include <string>

#include "net/StatusReporter.hpp"

namespace gmsl {

/// Serves GET /metrics (Prometheus) and GET /healthz. Bound in the constructor so
/// a port conflict fails at startup instead of silently disabling metrics.
class MetricsServer {
public:
    /// port 0 picks a free port (see port()). Throws std::runtime_error when binding fails.
    MetricsServer(IStatusProvider& provider, const std::string& bindAddress, int port);
    ~MetricsServer();
    MetricsServer(const MetricsServer&) = delete;
    MetricsServer& operator=(const MetricsServer&) = delete;

    void start();
    void stop();
    int port() const { return port_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    int port_{0};
};

}  // namespace gmsl
