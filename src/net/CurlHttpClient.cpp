#include "net/CurlHttpClient.hpp"

#include <mutex>
#include <stdexcept>

#ifdef GMSL_HAS_CURL
#include <curl/curl.h>
#endif

namespace gmsl {

#ifdef GMSL_HAS_CURL
namespace {
std::size_t appendBody(char* data, std::size_t size, std::size_t count, void* target) {
    auto& body = *static_cast<std::string*>(target);
    if (body.size() + size * count > kMaxHttpResponseBytes) return 0;  // curl gives up on the transfer
    body.append(data, size * count);
    return size * count;
}

void initCurlOnce() {
    // curl_global_init is not thread-safe; every client goes through here first.
    static std::once_flag once;
    std::call_once(once, [] {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) throw std::runtime_error("curl_global_init failed");
    });
}
}  // namespace

struct CurlHttpClient::Impl {
    std::mutex mutex;
    CURL* handle{nullptr};
    curl_slist* headers{nullptr};
    std::string baseUrl;
    std::string response;
    char errorBuffer[CURL_ERROR_SIZE]{};
};

bool CurlHttpClient::available() { return true; }

CurlHttpClient::CurlHttpClient(std::string baseUrl, std::chrono::milliseconds timeout, const HttpClientOptions& options)
    : impl_(std::make_unique<Impl>()) {
    initCurlOnce();
    while (!baseUrl.empty() && baseUrl.back() == '/') baseUrl.pop_back();
    impl_->baseUrl = std::move(baseUrl);
    impl_->handle = curl_easy_init();
    if (!impl_->handle) throw std::runtime_error("curl_easy_init failed");

    impl_->headers = curl_slist_append(impl_->headers, "Content-Type: application/json");
    if (!options.bearerToken.empty())
        impl_->headers = curl_slist_append(impl_->headers, ("Authorization: Bearer " + options.bearerToken).c_str());

    CURL* h = impl_->handle;
    const long ms = static_cast<long>(timeout.count());
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, impl_->headers);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, ms);
    curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, ms);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);  // no SIGALRM for timeouts in a multithreaded process
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, &appendBody);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &impl_->response);
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, impl_->errorBuffer);
#if LIBCURL_VERSION_NUM >= 0x075500  // 7.85 replaced the bitmask option
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    if (!options.caFile.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, options.caFile.c_str());
}

CurlHttpClient::~CurlHttpClient() {
    if (impl_->handle) curl_easy_cleanup(impl_->handle);
    curl_slist_free_all(impl_->headers);
}

HttpResponse CurlHttpClient::postJson(const std::string& path, const std::string& body) {
    std::lock_guard lock(impl_->mutex);
    CURL* h = impl_->handle;
    const std::string url = impl_->baseUrl + path;
    impl_->response.clear();
    impl_->errorBuffer[0] = '\0';
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));

    const CURLcode rc = curl_easy_perform(h);
    if (rc != CURLE_OK) {
        const std::string detail = impl_->errorBuffer[0] ? impl_->errorBuffer : curl_easy_strerror(rc);
        return HttpResponse{0, {}, detail};
    }
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    return HttpResponse{static_cast<int>(status), impl_->response, {}};
}

#else  // built without libcurl

struct CurlHttpClient::Impl {};

bool CurlHttpClient::available() { return false; }

CurlHttpClient::CurlHttpClient(std::string, std::chrono::milliseconds, const HttpClientOptions&) {
    throw std::runtime_error("this build has no libcurl (install libcurl4-openssl-dev and reconfigure)");
}

CurlHttpClient::~CurlHttpClient() = default;

HttpResponse CurlHttpClient::postJson(const std::string&, const std::string&) { return {}; }

#endif

}  // namespace gmsl
