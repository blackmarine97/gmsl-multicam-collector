#pragma once

#include <atomic>
#include <string>

#include "control/ControlCommand.hpp"
#include "net/MqttClient.hpp"

namespace gmsl {

/// Adapter MQTT <-> CommandDispatcher.
///   subscribe  gmsl/<deviceId>/cmd         command JSON
///   publish    gmsl/<deviceId>/cmd/ack     result JSON (always, also on errors)
///   publish    gmsl/<deviceId>/online      "true" on connect (retained), "false" as Will
class MqttControlChannel {
public:
    MqttControlChannel(mqtt::Client& client, const CommandDispatcher& dispatcher, std::string deviceId);

    /// Registers topics and handlers on the client; call before client.start().
    void attach();

    static std::string commandTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/cmd"; }
    static std::string ackTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/cmd/ack"; }
    static std::string onlineTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/online"; }

    std::uint64_t commandsReceived() const { return received_.load(); }
    std::uint64_t commandsRejected() const { return rejected_.load(); }

private:
    void handle(const mqtt::PublishMessage& message);

    mqtt::Client& client_;
    const CommandDispatcher& dispatcher_;
    const std::string deviceId_;
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> rejected_{0};
};

}  // namespace gmsl
