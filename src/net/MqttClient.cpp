#include "net/MqttClient.hpp"

#include <algorithm>

#include "core/Logger.hpp"

namespace gmsl::mqtt {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

Client::Client(ClientConfig config) : config_(std::move(config)) {}

Client::~Client() { stop(); }

void Client::subscribe(const std::string& topicFilter, std::uint8_t qos) {
    subscriptions_.emplace_back(topicFilter, std::min<std::uint8_t>(qos, 1));
}

void Client::onMessage(MessageHandler handler) { messageHandler_ = std::move(handler); }
void Client::onConnectionChange(ConnectionHandler handler) { connectionHandler_ = std::move(handler); }

void Client::start() {
    std::lock_guard lock(lifecycleMutex_);
    if (running_) return;
    running_ = true;
    thread_ = std::thread(&Client::run, this);
}

void Client::stop() {
    {
        std::lock_guard lock(lifecycleMutex_);
        if (!running_) return;
        running_ = false;
    }
    lifecycleCv_.notify_all();
    if (connected_.load()) {
        try {
            send(encodeDisconnect());
        } catch (const std::exception&) {
            // Connection already gone; nothing to tell the broker.
        }
    }
    {
        std::lock_guard lock(sendMutex_);
        socket_.shutdown();
    }
    if (thread_.joinable()) thread_.join();
}

bool Client::publish(const std::string& topic, const std::string& payload, bool retain) {
    if (!connected_.load()) return false;
    try {
        send(encodePublish(PublishMessage{topic, payload, 0, retain, 0}));
        sent_.fetch_add(1);
        return true;
    } catch (const std::exception& e) {
        setError(std::string("publish failed: ") + e.what());
        return false;
    }
}

ClientStats Client::stats() const {
    ClientStats s;
    s.connected = connected_.load();
    s.connects = connects_.load();
    s.messagesReceived = received_.load();
    s.messagesSent = sent_.load();
    std::lock_guard lock(errorMutex_);
    s.lastError = lastError_;
    return s;
}

void Client::send(const Bytes& bytes) {
    std::lock_guard lock(sendMutex_);
    if (!socket_.valid()) throw std::runtime_error("not connected");
    socket_.sendAll(bytes.data(), bytes.size());
    lastSend_ = Clock::now();
}

void Client::setConnected(bool connected) {
    if (connected_.exchange(connected) == connected) return;
    LOG_INFO("mqtt", (connected ? "connected to " : "disconnected from ") << config_.host << ':' << config_.port);
    if (connectionHandler_) connectionHandler_(connected);
}

void Client::setError(const std::string& error) {
    std::lock_guard lock(errorMutex_);
    lastError_ = error;
}

void Client::run() {
    auto backoff = config_.reconnectMin;
    auto isRunning = [this] {
        std::lock_guard lock(lifecycleMutex_);
        return running_;
    };

    while (isRunning()) {
        if (connectOnce()) {
            backoff = config_.reconnectMin;
            session();
            setConnected(false);
            std::lock_guard lock(sendMutex_);
            socket_.close();
        }
        std::unique_lock lock(lifecycleMutex_);
        if (!running_) break;
        LOG_DEBUG("mqtt", "reconnect in " << backoff.count() << " ms");
        lifecycleCv_.wait_for(lock, backoff, [&] { return !running_; });
        backoff = std::min(backoff * 2, config_.reconnectMax);
    }
}

bool Client::connectOnce() {
    try {
        auto sock = net::TcpSocket::connect(config_.host, config_.port, config_.connectTimeout);
        {
            std::lock_guard lock(sendMutex_);
            socket_ = std::move(sock);
        }
        send(encodeConnect(config_.connect));

        PacketParser parser;
        std::uint8_t buf[256];
        const auto deadline = Clock::now() + 5s;
        while (Clock::now() < deadline) {
            const auto r = socket_.receive(buf, sizeof(buf), 200ms);
            if (r.status == net::TcpSocket::RecvStatus::Closed || r.status == net::TcpSocket::RecvStatus::Error)
                throw std::runtime_error("closed during CONNECT");
            if (r.status != net::TcpSocket::RecvStatus::Data) continue;
            parser.feed(buf, r.bytes);
            if (auto p = parser.next()) {
                if (p->type != PacketType::ConnAck) throw ProtocolError("expected CONNACK");
                if (const auto rc = decodeConnAck(*p); rc != 0)
                    throw std::runtime_error("broker refused connection, rc=" + std::to_string(rc));
                connects_.fetch_add(1);
                return true;
            }
        }
        throw std::runtime_error("CONNACK timeout");
    } catch (const std::exception& e) {
        setError(e.what());
        LOG_DEBUG("mqtt", "connect failed: " << e.what());
        std::lock_guard lock(sendMutex_);
        socket_.close();
        return false;
    }
}

void Client::session() {
    try {
        for (const auto& [topic, qos] : subscriptions_) send(encodeSubscribe(nextPacketId_++, topic, qos));
        setConnected(true);

        const auto keepAlive = std::chrono::seconds(config_.connect.keepAliveSec);
        bool pingOutstanding = false;
        auto pingSentAt = Clock::now();
        PacketParser parser;
        std::uint8_t buf[4096];

        for (;;) {
            {
                std::lock_guard lock(lifecycleMutex_);
                if (!running_) return;
            }
            const auto r = socket_.receive(buf, sizeof(buf), 200ms);
            if (r.status == net::TcpSocket::RecvStatus::Closed || r.status == net::TcpSocket::RecvStatus::Error) {
                setError("connection lost");
                return;
            }
            if (r.status == net::TcpSocket::RecvStatus::Data) {
                parser.feed(buf, r.bytes);
                while (auto p = parser.next()) {
                    switch (p->type) {
                        case PacketType::Publish: {
                            const auto msg = decodePublish(*p);
                            if (msg.qos == 1) send(encodePubAck(msg.packetId));
                            received_.fetch_add(1);
                            if (messageHandler_) {
                                try {
                                    messageHandler_(msg);
                                } catch (const std::exception& e) {
                                    LOG_ERROR("mqtt", "message handler threw: " << e.what());
                                }
                            }
                            break;
                        }
                        case PacketType::PingResp: pingOutstanding = false; break;
                        case PacketType::SubAck: {
                            std::uint16_t id = 0;
                            for (auto code : decodeSubAck(*p, id))
                                if (code == 0x80) LOG_WARN("mqtt", "subscription " << id << " rejected by broker");
                            break;
                        }
                        default: break;
                    }
                }
            }

            if (keepAlive.count() == 0) continue;
            const auto now = Clock::now();
            if (pingOutstanding && now - pingSentAt > keepAlive) {
                setError("keep-alive timeout");
                return;
            }
            Clock::time_point lastSend;
            {
                std::lock_guard lock(sendMutex_);
                lastSend = lastSend_;
            }
            if (!pingOutstanding && now - lastSend >= keepAlive / 2) {
                send(encodePingReq());
                pingOutstanding = true;
                pingSentAt = now;
            }
        }
    } catch (const std::exception& e) {
        setError(e.what());
        LOG_WARN("mqtt", "session ended: " << e.what());
    }
}

}  // namespace gmsl::mqtt
