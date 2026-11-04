#include "net/MqttControlChannel.hpp"

#include "core/Logger.hpp"

namespace gmsl {

MqttControlChannel::MqttControlChannel(mqtt::Client& client, const CommandDispatcher& dispatcher, std::string deviceId)
    : client_(client), dispatcher_(dispatcher), deviceId_(std::move(deviceId)) {}

void MqttControlChannel::attach() {
    client_.subscribe(commandTopic(deviceId_), 1);
    client_.onMessage([this](const mqtt::PublishMessage& m) { handle(m); });
    client_.onConnectionChange([this](bool connected) {
        if (connected) client_.publish(onlineTopic(deviceId_), "true", /*retain*/ true);
    });
}

void MqttControlChannel::handle(const mqtt::PublishMessage& message) {
    if (message.topic != commandTopic(deviceId_)) return;
    received_.fetch_add(1);

    const auto parsed = parseControlCommand(message.payload);
    ControlCommand command;
    CommandResult result;
    if (const auto* error = std::get_if<std::string>(&parsed)) {
        command.name = "<invalid>";
        result = CommandResult::failure(*error);
    } else {
        command = std::get<ControlCommand>(parsed);
        result = dispatcher_.dispatch(command);
    }
    if (!result.ok) rejected_.fetch_add(1);

    LOG_INFO("control", "command '" << command.name << "' id=" << command.requestId << " -> "
                                    << (result.ok ? "ok" : "rejected") << ": " << result.message);
    client_.publish(ackTopic(deviceId_), toAckPayload(command, result));
}

void MqttControlChannel::announceOffline() {
    // A clean DISCONNECT discards the Will, so the retained "true" must be replaced here.
    client_.publish(onlineTopic(deviceId_), "false", /*retain*/ true);
}

void MqttControlChannel::publishEvent(const nlohmann::json& event) {
    client_.publish(eventTopic(deviceId_), event.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

}  // namespace gmsl
