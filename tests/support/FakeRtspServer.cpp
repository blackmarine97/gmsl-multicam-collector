#include "support/FakeRtspServer.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <stdexcept>
#include <vector>

namespace gmsl::test {
using namespace std::chrono_literals;

namespace {
std::string headerValue(const std::string& request, const std::string& name) {
    const auto at = request.find("\r\n" + name + ": ");
    if (at == std::string::npos) return {};
    const auto begin = at + name.size() + 4;
    return request.substr(begin, request.find("\r\n", begin) - begin);
}
}  // namespace

FakeRtspServer::FakeRtspServer(std::string rtpmap, std::string fmtp)
    : sdp_("v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=cam\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\nm=video 0 RTP/AVP 96\r\n"
           "a=rtpmap:96 " + rtpmap + "\r\n" + (fmtp.empty() ? "" : "a=fmtp:96 " + fmtp + "\r\n") +
           "a=control:track0\r\n") {
    rtpFd_ = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof(addr);
    if (rtpFd_ < 0 || ::bind(rtpFd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::getsockname(rtpFd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        if (rtpFd_ >= 0) ::close(rtpFd_);
        throw std::runtime_error("FakeRtspServer: no UDP port for RTP");
    }
    rtpPort_ = ntohs(addr.sin_port);
    thread_ = std::thread(&FakeRtspServer::run, this);
}

FakeRtspServer::~FakeRtspServer() {
    running_.store(false);
    thread_.join();
    ::close(rtpFd_);
}

void FakeRtspServer::run() {
    while (running_.load()) {
        auto client = listener_.accept(50ms);
        if (!client) continue;
        drop_.store(false);
        try {
            serve(*client);
        } catch (const std::exception&) {
            // The client went away mid-send: wait for the next one.
        }
    }
}

void FakeRtspServer::serve(net::TcpSocket& client) {
    std::string in;
    bool playing = false;
    std::array<std::uint8_t, 4096> chunk{};
    while (running_.load() && !drop_.load()) {
        const auto r = client.receive(chunk.data(), chunk.size(), playing ? 2ms : 50ms);
        if (r.status == net::IByteStream::RecvStatus::Data) {
            in.append(reinterpret_cast<const char*>(chunk.data()), r.bytes);
        } else if (r.status != net::IByteStream::RecvStatus::Timeout) {
            return;
        }
        while (!in.empty()) {
            if (in[0] == '$') {  // the client's RTCP reports, interleaved
                if (in.size() < 4) break;
                const std::size_t size = 4u + (static_cast<std::uint8_t>(in[2]) << 8 | static_cast<std::uint8_t>(in[3]));
                if (in.size() < size) break;
                in.erase(0, size);
                continue;
            }
            const auto end = in.find("\r\n\r\n");
            if (end == std::string::npos) break;
            const std::string request = in.substr(0, end + 2);
            in.erase(0, end + 4);
            if (!answer(client, request, playing)) return;
        }
        if (playing) forwardPendingRtp(client);
    }
}

bool FakeRtspServer::answer(net::TcpSocket& client, const std::string& request, bool& playing) {
    const std::string method = request.substr(0, request.find(' '));
    std::string status = "200 OK";
    std::string headers;
    std::string body;
    bool startPlaying = false;
    if (method == "OPTIONS") {
        headers = "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN\r\n";
    } else if (method == "DESCRIBE") {
        headers = "Content-Base: " + url() + "/\r\nContent-Type: application/sdp\r\n";
        body = sdp_;
    } else if (method == "SETUP") {
        if (headerValue(request, "Transport").find("RTP/AVP/TCP") == std::string::npos) {
            refused_.fetch_add(1);
            status = "461 Unsupported Transport";
        } else {
            headers = "Session: 1\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n";
        }
    } else if (method == "PLAY") {
        headers = "Session: 1\r\n";
        startPlaying = true;
    }
    const std::string reply = "RTSP/1.0 " + status + "\r\nCSeq: " + headerValue(request, "CSeq") + "\r\n" + headers +
                              (body.empty() ? "" : "Content-Length: " + std::to_string(body.size()) + "\r\n") + "\r\n" +
                              body;
    client.sendAll(reinterpret_cast<const std::uint8_t*>(reply.data()), reply.size());
    if (startPlaying) {
        discardPendingRtp();  // live: start from now, not from what queued up before
        playing = true;
        plays_.fetch_add(1);
    }
    return method != "TEARDOWN";
}

void FakeRtspServer::discardPendingRtp() {
    std::uint8_t byte;
    while (::recv(rtpFd_, &byte, 1, MSG_DONTWAIT) >= 0) {
    }
}

void FakeRtspServer::forwardPendingRtp(net::TcpSocket& client) {
    std::vector<std::uint8_t> packet(4 + 65535);
    for (;;) {
        const ssize_t n = ::recv(rtpFd_, packet.data() + 4, packet.size() - 4, MSG_DONTWAIT);
        if (n <= 0) return;
        packet[0] = '$';
        packet[1] = 0;  // channel 0: RTP
        packet[2] = static_cast<std::uint8_t>(n >> 8);
        packet[3] = static_cast<std::uint8_t>(n & 0xff);
        client.sendAll(packet.data(), 4 + static_cast<std::size_t>(n));
    }
}

}  // namespace gmsl::test
