#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "net/MqttCodec.hpp"
#include "net/TcpSocket.hpp"
#include "net/TlsStream.hpp"

namespace gmsl::mqtt {

struct ClientConfig {
    std::string host{"localhost"};
    std::uint16_t port{1883};
    ConnectOptions connect;
    std::chrono::milliseconds connectTimeout{3000};
    std::chrono::milliseconds reconnectMin{500};
    std::chrono::milliseconds reconnectMax{10'000};
    std::optional<net::TlsOptions> tls;
};

struct ClientStats {
    bool connected{false};
    std::uint64_t connects{0};
    std::uint64_t messagesReceived{0};
    std::uint64_t messagesSent{0};
    std::string lastError;
};

/// Small MQTT 3.1.1 client: one I/O thread, automatic reconnect with
/// exponential backoff, subscriptions re-sent after every reconnect, keep-alive
/// pings. Message callbacks run on the I/O thread and may call publish().
class Client {
public:
    using MessageHandler = std::function<void(const PublishMessage&)>;
    using ConnectionHandler = std::function<void(bool connected)>;

    explicit Client(ClientConfig config);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    /// Remembered and (re)subscribed on every connection.
    void subscribe(const std::string& topicFilter, std::uint8_t qos = 1);
    void onMessage(MessageHandler handler);
    void onConnectionChange(ConnectionHandler handler);

    void start();
    /// Sends DISCONNECT (so the broker does not publish the Will) and joins.
    void stop();

    /// QoS 0 fire-and-forget. Returns false when not connected.
    bool publish(const std::string& topic, const std::string& payload, bool retain = false);
    bool isConnected() const { return connected_.load(); }
    ClientStats stats() const;

private:
    void run();
    bool connectOnce();
    void session();
    void send(const Bytes& bytes);
    void setConnected(bool connected);
    void setError(const std::string& error);

    ClientConfig config_;
    std::vector<std::pair<std::string, std::uint8_t>> subscriptions_;
    MessageHandler messageHandler_;
    ConnectionHandler connectionHandler_;

    std::mutex lifecycleMutex_;
    std::condition_variable lifecycleCv_;
    bool running_{false};
    std::thread thread_;

    std::mutex sendMutex_;
    std::unique_ptr<net::IByteStream> stream_;
    std::chrono::steady_clock::time_point lastSend_;
    std::uint16_t nextPacketId_{1};

    std::atomic<bool> connected_{false};
    std::atomic<std::uint64_t> connects_{0};
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> sent_{0};
    mutable std::mutex errorMutex_;
    std::string lastError_;
};

}  // namespace gmsl::mqtt
