#pragma once

#include <chrono>
#include <memory>
#include <string>

#include "net/HttpClient.hpp"

namespace gmsl {

/// libcurl implementation of IHttpClient: the one used for status reports when
/// the build finds libcurl (GMSL_HAS_CURL). One easy handle is reused, so the
/// connection is kept alive between reports; a mutex serializes requests because
/// a handle must not be used by two threads at once.
///
/// HTTPS uses libcurl's own TLS, so it works without -DGMSL_ENABLE_TLS.
class CurlHttpClient final : public IHttpClient {
public:
    /// baseUrl like "http://status-server:8080"; paths are appended to it.
    CurlHttpClient(std::string baseUrl, std::chrono::milliseconds timeout, const HttpClientOptions& options = {});
    ~CurlHttpClient() override;
    CurlHttpClient(const CurlHttpClient&) = delete;
    CurlHttpClient& operator=(const CurlHttpClient&) = delete;

    HttpResponse postJson(const std::string& path, const std::string& body) override;

    /// True when this build links libcurl.
    static bool available();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace gmsl
