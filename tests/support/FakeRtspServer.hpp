#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

#include "net/TcpSocket.hpp"

namespace gmsl::test {

/// Single-client in-process RTSP camera for integration tests. It speaks real RTSP
/// 1.0 over TCP (OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN) and sends the video as RTP
/// interleaved on that connection, which is what "-rtsp_transport tcp" asks a camera
/// for. The RTP packets come from a local ffmpeg sending to rtpPort() ("-f rtp").
class FakeRtspServer {
public:
    /// `rtpmap` and `fmtp` describe payload type 96, e.g. "H264/90000", "packetization-mode=1".
    FakeRtspServer(std::string rtpmap, std::string fmtp);
    ~FakeRtspServer();

    std::string url() const { return "rtsp://127.0.0.1:" + std::to_string(listener_.port()) + "/cam"; }
    std::uint16_t rtpPort() const { return rtpPort_; }

    /// Closes the current connection, like a camera that rebooted.
    void dropClient() { drop_.store(true); }
    /// Clients that got as far as PLAY.
    int playCount() const { return plays_.load(); }
    /// SETUP requests refused because they did not ask for TCP.
    int refusedTransports() const { return refused_.load(); }

private:
    void run();
    void serve(net::TcpSocket& client);
    /// Answers one request. False ends the session (TEARDOWN).
    bool answer(net::TcpSocket& client, const std::string& request, bool& playing);
    void discardPendingRtp();
    void forwardPendingRtp(net::TcpSocket& client);

    const std::string sdp_;
    net::TcpListener listener_;
    int rtpFd_{-1};
    std::uint16_t rtpPort_{0};
    std::atomic<bool> running_{true};
    std::atomic<bool> drop_{false};
    std::atomic<int> plays_{0};
    std::atomic<int> refused_{0};
    std::thread thread_;
};

}  // namespace gmsl::test
