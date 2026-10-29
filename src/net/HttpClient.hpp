#pragma once

#include <chrono>
#include <memory>
#include <string>

namespace gmsl {

struct HttpResponse {
    int status{0};  // 0 = transport error (no HTTP response at all)
    std::string body;
    std::string error;
    bool ok() const { return status >= 200 && status < 300; }
};

class IHttpClient {
public:
    virtual ~IHttpClient() = default;
    virtual HttpResponse postJson(const std::string& path, const std::string& body) = 0;
};

/// cpp-httplib implementation (pimpl keeps httplib.h out of every other TU).
class HttpLibClient final : public IHttpClient {
public:
    /// baseUrl like "http://status-server:8080"
    HttpLibClient(const std::string& baseUrl, std::chrono::milliseconds timeout);
    ~HttpLibClient() override;

    HttpResponse postJson(const std::string& path, const std::string& body) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace gmsl
