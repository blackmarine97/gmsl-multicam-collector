#pragma once

#include <atomic>
#include <mutex>
#include <string>

#include <nlohmann/json.hpp>

#include "control/ControlCommand.hpp"
#include "net/MqttClient.hpp"

namespace gmsl {

/// Topics named in the assignment (§3.5). Configurable because a broker shared by
/// several collectors needs one pair per device; empty disables a topic.
struct SharedTopics {
    std::string control{"video/control"};  // subscribe: start/stop (and any other command)
    std::string status{"video/status"};    // publish: status document (retained)
};

/// Adapter MQTT <-> CommandDispatcher.
///   subscribe  gmsl/<deviceId>/cmd         command JSON
///   publish    gmsl/<deviceId>/cmd/ack     result JSON (always, also on errors)
///   publish    gmsl/<deviceId>/online      "true" on connect, "false" on clean stop or as Will (retained)
///   subscribe  video/control               command JSON, or just "start" / "stop"; with a "deviceId",
///                                          only that device obeys
///   publish    video/control/ack           result JSON
///   publish    video/status                status JSON (retained), see publishStatus()
class MqttControlChannel {
public:
    MqttControlChannel(mqtt::Client& client, const CommandDispatcher& dispatcher, std::string deviceId,
                       SharedTopics shared = {});

    /// Registers topics and handlers on the client; call before client.start().
    void attach();
    /// Rejects every later command, after the one being carried out (if any) is done.
    /// The connection stays up, so the final status can still be published.
    void refuseCommands();
    /// Publishes online=false; call before a graceful client.stop().
    void announceOffline();
    /// Best-effort QoS 0 notification on gmsl/<deviceId>/event (e.g. channel down).
    void publishEvent(const nlohmann::json& event);
    /// Publishes the status document on the shared status topic, retained so a new
    /// subscriber gets the latest at once. False when not connected or disabled.
    bool publishStatus(const nlohmann::json& status);

    static std::string commandTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/cmd"; }
    static std::string ackTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/cmd/ack"; }
    static std::string onlineTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/online"; }
    static std::string eventTopic(const std::string& deviceId) { return "gmsl/" + deviceId + "/event"; }

    std::uint64_t commandsReceived() const { return received_.load(); }
    std::uint64_t commandsRejected() const { return rejected_.load(); }
    std::uint64_t statusPublished() const { return statusPublished_.load(); }

private:
    void handle(const mqtt::PublishMessage& message);

    mqtt::Client& client_;
    const CommandDispatcher& dispatcher_;
    const std::string deviceId_;
    const SharedTopics shared_;
    std::mutex dispatchMutex_;
    bool refusing_{false};  // guarded by dispatchMutex_
    std::atomic<std::uint64_t> received_{0};
    std::atomic<std::uint64_t> rejected_{0};
    std::atomic<std::uint64_t> statusPublished_{0};
};

/// The command in a payload on the shared control topic: a JSON command, or a bare
/// word such as "start" (surrounding whitespace and quotes ignored) for {"command": word}.
std::string normalizeSharedCommand(const std::string& payload);

}  // namespace gmsl
