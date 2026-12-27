#include "net/MetricsServer.hpp"

#include <stdexcept>
#include <thread>

#include <httplib.h>

#include "core/Logger.hpp"
#include "net/PrometheusFormat.hpp"

namespace gmsl {

struct MetricsServer::Impl {
    httplib::Server server;
    std::thread thread;
};

MetricsServer::MetricsServer(IStatusProvider& provider, const std::string& bindAddress, int port)
    : impl_(std::make_unique<Impl>()) {
    // httplib's default SO_REUSEPORT would let a second collector bind the same port
    // silently, and scrapes would then alternate between two devices' values.
    impl_->server.set_socket_options([](socket_t sock) {
        const int one = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    });
    // A few connections at a time, one request each. Without a limit, clients could use up the
    // process's file descriptors, and the recorder needs those to open its next segment.
    impl_->server.new_task_queue = [] { return new httplib::ThreadPool(2, 4, 16); };
    impl_->server.set_keep_alive_parking(false);  // would hold silent connections outside these limits
    impl_->server.set_keep_alive_max_count(1);
    impl_->server.set_read_timeout(2);
    impl_->server.set_write_timeout(2);
    impl_->server.Get("/metrics", [&provider](const httplib::Request&, httplib::Response& res) {
        try {
            res.set_content(renderPrometheus(provider.collectStatus()), "text/plain; version=0.0.4");
        } catch (const std::exception& e) {
            res.status = 500;
            res.set_content(e.what(), "text/plain");
        }
    });
    impl_->server.Get("/healthz", [](const httplib::Request&, httplib::Response& res) {
        res.set_content("ok\n", "text/plain");
    });

    if (port == 0) {
        port_ = impl_->server.bind_to_any_port(bindAddress);
        if (port_ <= 0) throw std::runtime_error("metrics: cannot bind " + bindAddress);
    } else {
        if (!impl_->server.bind_to_port(bindAddress, port))
            throw std::runtime_error("metrics: cannot bind " + bindAddress + ":" + std::to_string(port));
        port_ = port;
    }
}

MetricsServer::~MetricsServer() { stop(); }

void MetricsServer::start() {
    if (impl_->thread.joinable()) return;
    impl_->thread = std::thread([this] { impl_->server.listen_after_bind(); });
    impl_->server.wait_until_ready();
    LOG_INFO("metrics", "serving /metrics on port " << port_);
}

void MetricsServer::stop() {
    impl_->server.stop();
    if (impl_->thread.joinable()) impl_->thread.join();
}

}  // namespace gmsl
