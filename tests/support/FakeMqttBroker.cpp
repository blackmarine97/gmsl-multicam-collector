#include "support/FakeMqttBroker.hpp"

#include <algorithm>

namespace gmsl::test {

using namespace std::chrono_literals;

FakeMqttBroker::FakeMqttBroker() : thread_(&FakeMqttBroker::run, this) {}

FakeMqttBroker::~FakeMqttBroker() {
    running_.store(false);
    dropClient();
    if (thread_.joinable()) thread_.join();
}

void FakeMqttBroker::run() {
    while (running_.load()) {
        auto client = listener_.accept(100ms);
        if (!client) continue;
        {
            std::lock_guard lock(mutex_);
            active_ = &*client;
        }
        serve(*client);
        std::lock_guard lock(mutex_);
        active_ = nullptr;
        subscriptions_.clear();
    }
}

void FakeMqttBroker::serve(net::TcpSocket& client) {
    mqtt::PacketParser parser;
    std::uint8_t buf[4096];
    auto send = [&](const mqtt::Bytes& b) {
        std::lock_guard lock(mutex_);
        client.sendAll(b.data(), b.size());
    };
    try {
        while (running_.load()) {
            const auto r = client.receive(buf, sizeof(buf), 50ms);
            if (r.status == net::TcpSocket::RecvStatus::Closed || r.status == net::TcpSocket::RecvStatus::Error) return;
            if (r.status != net::TcpSocket::RecvStatus::Data) continue;
            parser.feed(buf, r.bytes);
            while (auto p = parser.next()) {
                switch (p->type) {
                    case mqtt::PacketType::Connect: {
                        auto options = mqtt::decodeConnect(*p);
                        {
                            std::lock_guard lock(mutex_);
                            lastConnect_ = options;
                        }
                        connects_.fetch_add(1);
                        send(mqtt::encodeConnAck(false, 0));
                        break;
                    }
                    case mqtt::PacketType::Subscribe: {
                        const auto req = mqtt::decodeSubscribe(*p);
                        std::vector<std::uint8_t> codes;
                        {
                            std::lock_guard lock(mutex_);
                            for (const auto& [topic, qos] : req.topics) {
                                subscriptions_.push_back(topic);
                                codes.push_back(qos);
                            }
                        }
                        cv_.notify_all();
                        send(mqtt::encodeSubAck(req.packetId, codes));
                        break;
                    }
                    case mqtt::PacketType::Publish: {
                        auto msg = mqtt::decodePublish(*p);
                        if (msg.qos == 1) send(mqtt::encodePubAck(msg.packetId));
                        {
                            std::lock_guard lock(mutex_);
                            received_.push_back(std::move(msg));
                        }
                        cv_.notify_all();
                        break;
                    }
                    case mqtt::PacketType::PingReq:
                        pings_.fetch_add(1);
                        if (answerPings_.load()) send(mqtt::encodePingResp());
                        break;
                    case mqtt::PacketType::Disconnect: return;
                    default: break;
                }
            }
        }
    } catch (const std::exception&) {
        // Connection dropped by dropClient() or protocol error: just end the session.
    }
}

bool FakeMqttBroker::publishToClient(const std::string& topic, const std::string& payload, bool retained) {
    std::lock_guard lock(mutex_);
    if (!active_) return false;
    const auto bytes = mqtt::encodePublish(mqtt::PublishMessage{topic, payload, 1, retained, nextId_++});
    try {
        active_->sendAll(bytes.data(), bytes.size());
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void FakeMqttBroker::dropClient() {
    std::lock_guard lock(mutex_);
    if (active_) active_->shutdown();
}

bool FakeMqttBroker::waitForSubscription(const std::string& topic, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return cv_.wait_for(lock, timeout, [&] {
        return std::find(subscriptions_.begin(), subscriptions_.end(), topic) != subscriptions_.end();
    });
}

std::optional<mqtt::PublishMessage> FakeMqttBroker::waitForPublish(const std::string& topic,
                                                                   std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    std::optional<mqtt::PublishMessage> found;
    cv_.wait_for(lock, timeout, [&] {
        for (auto it = received_.begin(); it != received_.end(); ++it) {
            if (it->topic == topic) {
                found = *it;
                received_.erase(it);
                return true;
            }
        }
        return false;
    });
    return found;
}

std::optional<mqtt::ConnectOptions> FakeMqttBroker::lastConnect() const {
    std::lock_guard lock(mutex_);
    return lastConnect_;
}

}  // namespace gmsl::test
