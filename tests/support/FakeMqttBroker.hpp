#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "net/MqttCodec.hpp"
#include "net/TcpSocket.hpp"

namespace gmsl::test {

/// Single-client in-process MQTT broker for integration tests. It speaks the
/// real wire protocol over a real TCP socket, so the client is exercised
/// end-to-end (framing, keep-alive, reconnect) without an external Mosquitto.
class FakeMqttBroker {
public:
    FakeMqttBroker();
    ~FakeMqttBroker();

    std::uint16_t port() const { return listener_.port(); }

    /// Sends a PUBLISH (QoS 1) to the connected client. `retained`: as a stored message is
    /// delivered to a new subscriber.
    bool publishToClient(const std::string& topic, const std::string& payload, bool retained = false);
    /// Drops the current TCP connection (simulates broker restart / network loss).
    void dropClient();

    bool waitForSubscription(const std::string& topic, std::chrono::milliseconds timeout);
    std::optional<mqtt::PublishMessage> waitForPublish(const std::string& topic, std::chrono::milliseconds timeout);

    /// false: PINGREQ is read but never answered (a broker that hangs without closing).
    void setAnswerPings(bool answer) { answerPings_.store(answer); }
    int pingCount() const { return pings_.load(); }

    int connectCount() const { return connects_.load(); }
    std::optional<mqtt::ConnectOptions> lastConnect() const;

private:
    void run();
    void serve(net::TcpSocket& client);

    net::TcpListener listener_;
    std::atomic<bool> running_{true};
    std::thread thread_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    net::TcpSocket* active_{nullptr};
    std::vector<std::string> subscriptions_;
    std::vector<mqtt::PublishMessage> received_;
    std::optional<mqtt::ConnectOptions> lastConnect_;
    std::atomic<int> connects_{0};
    std::atomic<bool> answerPings_{true};
    std::atomic<int> pings_{0};
    std::uint16_t nextId_{1};
};

}  // namespace gmsl::test
