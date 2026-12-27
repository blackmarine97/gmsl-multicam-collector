#include "net/MqttControlChannel.hpp"

#include <algorithm>
#include <cctype>

#include "core/Logger.hpp"

namespace gmsl {

std::string normalizeSharedCommand(const std::string& payload) {
    auto begin = payload.begin();
    auto end = payload.end();
    auto blank = [](unsigned char c) { return std::isspace(c) || c == '"'; };
    while (begin != end && blank(static_cast<unsigned char>(*begin))) ++begin;
    while (end != begin && blank(static_cast<unsigned char>(*(end - 1)))) --end;
    const std::string word(begin, end);
    const bool bareWord = !word.empty() && std::all_of(word.begin(), word.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_';
    });
    return bareWord ? nlohmann::json{{"command", word}}.dump() : payload;
}

MqttControlChannel::MqttControlChannel(mqtt::Client& client, const CommandDispatcher& dispatcher, std::string deviceId,
                                       SharedTopics shared)
    : client_(client), dispatcher_(dispatcher), deviceId_(std::move(deviceId)), shared_(std::move(shared)) {}

void MqttControlChannel::attach() {
    client_.subscribe(commandTopic(deviceId_), 1);
    if (!shared_.control.empty()) client_.subscribe(shared_.control, 1);
    client_.onMessage([this](const mqtt::PublishMessage& m) { handle(m); });
    client_.onConnectionChange([this](bool connected) {
        if (connected) client_.publish(onlineTopic(deviceId_), "true", /*retain*/ true);
    });
}

void MqttControlChannel::handle(const mqtt::PublishMessage& message) {
    const bool shared = !shared_.control.empty() && message.topic == shared_.control;
    if (!shared && message.topic != commandTopic(deviceId_)) return;

    // The broker keeps a message published as retained and hands it out at every connect: an
    // old "stop" would end each recording right after its start. Someone subscribed at the
    // time of publishing gets it without the flag, so sent live, the command still works.
    if (message.retain) {
        LOG_WARN("control", "ignoring a command the broker had stored (retained) on " << message.topic);
        return;
    }

    const auto parsed = parseControlCommand(shared ? normalizeSharedCommand(message.payload) : message.payload);
    // Every collector on the broker hears the shared topic; the one addressed answers.
    const auto* addressed = std::get_if<ControlCommand>(&parsed);
    if (shared && addressed && !addressed->deviceId.empty() && addressed->deviceId != deviceId_) return;
    received_.fetch_add(1);

    ControlCommand command;
    CommandResult result;
    if (const auto* error = std::get_if<std::string>(&parsed)) {
        command.name = "<invalid>";
        result = CommandResult::failure(*error);
    } else {
        command = std::get<ControlCommand>(parsed);
        std::lock_guard lock(dispatchMutex_);
        result = refusing_ ? CommandResult::failure("the collector is shutting down") : dispatcher_.dispatch(command);
    }
    if (!result.ok) rejected_.fetch_add(1);

    LOG_INFO("control", "command '" << command.name << "' id=" << command.requestId << " on " << message.topic << " -> "
                                    << (result.ok ? "ok" : "rejected") << ": " << result.message);
    client_.publish(shared ? shared_.control + "/ack" : ackTopic(deviceId_), toAckPayload(command, result));
}

void MqttControlChannel::refuseCommands() {
    std::lock_guard lock(dispatchMutex_);
    refusing_ = true;
}

void MqttControlChannel::announceOffline() {
    // A clean DISCONNECT discards the Will, so the retained "true" must be replaced here.
    client_.publish(onlineTopic(deviceId_), "false", /*retain*/ true);
}

void MqttControlChannel::publishEvent(const nlohmann::json& event) {
    client_.publish(eventTopic(deviceId_), event.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

bool MqttControlChannel::publishStatus(const nlohmann::json& status) {
    if (shared_.status.empty()) return false;
    const bool sent = client_.publish(shared_.status, status.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
                                      /*retain*/ true);
    if (sent) statusPublished_.fetch_add(1);
    return sent;
}

}  // namespace gmsl
