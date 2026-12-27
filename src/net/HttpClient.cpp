#include "net/HttpClient.hpp"

#include <mutex>

#include <httplib.h>

namespace gmsl {

struct HttpLibClient::Impl {
    std::mutex mutex;  // httplib::Client is not safe for concurrent requests
    httplib::Client client;
    explicit Impl(const std::string& baseUrl) : client(baseUrl) {}
};

HttpLibClient::HttpLibClient(const std::string& baseUrl, std::chrono::milliseconds timeout, const HttpClientOptions& options)
    : impl_(std::make_unique<Impl>(baseUrl)) {
    if (!options.bearerToken.empty())
        impl_->client.set_default_headers({{"Authorization", "Bearer " + options.bearerToken}});
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
    if (!options.caFile.empty()) impl_->client.set_ca_cert_path(options.caFile);
#endif
    const auto secs = static_cast<time_t>(timeout.count() / 1000);
    const auto usecs = static_cast<time_t>((timeout.count() % 1000) * 1000);
    impl_->client.set_connection_timeout(secs, usecs);
    impl_->client.set_read_timeout(secs, usecs);
    impl_->client.set_write_timeout(secs, usecs);
    impl_->client.set_keep_alive(true);
    impl_->client.set_payload_max_length(kMaxHttpResponseBytes);
}

HttpLibClient::~HttpLibClient() = default;

HttpResponse HttpLibClient::postJson(const std::string& path, const std::string& body) {
    std::lock_guard lock(impl_->mutex);
    auto result = impl_->client.Post(path, body, "application/json");
    if (!result) return HttpResponse{0, {}, httplib::to_string(result.error())};
    return HttpResponse{result->status, result->body, {}};
}

}  // namespace gmsl
