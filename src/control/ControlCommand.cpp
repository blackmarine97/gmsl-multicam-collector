#include "control/ControlCommand.hpp"

#include <algorithm>
#include <stdexcept>

namespace gmsl {
namespace {
/// Deepest bracket nesting in `text`, ignoring brackets inside strings.
/// Copying a parsed json value recurses once per level, so a payload like
/// [[[[... a hundred thousand deep would overflow the MQTT thread's stack.
std::size_t nestingDepth(std::string_view text) {
    std::size_t depth = 0, deepest = 0;
    bool inString = false, escaped = false;
    for (const char c : text) {
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            deepest = std::max(deepest, ++depth);
        } else if ((c == '}' || c == ']') && depth > 0) {
            --depth;
        }
    }
    return deepest;
}
}  // namespace

std::variant<ControlCommand, std::string> parseControlCommand(std::string_view payload) {
    if (payload.size() > kMaxCommandBytes)
        return "command larger than " + std::to_string(kMaxCommandBytes) + " bytes";
    if (nestingDepth(payload) > kMaxCommandDepth)
        return "command nested deeper than " + std::to_string(kMaxCommandDepth) + " levels";
    nlohmann::json j;
    try {
        j = nlohmann::json::parse(payload);
    } catch (const nlohmann::json::exception& e) {
        // Not only parse_error: a number like 1e400 throws out_of_range.
        return std::string("invalid JSON: ") + e.what();
    }
    if (!j.is_object()) return std::string("command must be a JSON object");

    ControlCommand cmd;
    const auto command = j.find("command");
    if (command == j.end() || !command->is_string() || command->get<std::string>().empty())
        return std::string("missing string field 'command'");
    cmd.name = command->get<std::string>();

    if (const auto id = j.find("id"); id != j.end()) {
        if (id->is_string()) cmd.requestId = id->get<std::string>();
        else if (id->is_number_integer()) cmd.requestId = std::to_string(id->get<long long>());
        else return std::string("'id' must be a string or integer");
    }
    if (const auto device = j.find("deviceId"); device != j.end()) {
        if (!device->is_string()) return std::string("'deviceId' must be a string");
        cmd.deviceId = device->get<std::string>();
    }
    if (const auto params = j.find("params"); params != j.end()) {
        if (!params->is_object()) return std::string("'params' must be an object");
        cmd.params = *params;
    }
    return cmd;
}

nlohmann::json toAckJson(const ControlCommand& cmd, const CommandResult& result) {
    return {{"id", cmd.requestId}, {"command", cmd.name}, {"ok", result.ok}, {"message", result.message},
            {"data", result.data}};
}

std::string toAckPayload(const ControlCommand& cmd, const CommandResult& result) {
    // Parser error messages quote the raw input, which may not be valid UTF-8.
    return toAckJson(cmd, result).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

void CommandDispatcher::registerHandler(const std::string& name, std::unique_ptr<ICommandHandler> handler) {
    if (!handler) throw std::invalid_argument("null handler for " + name);
    if (!handlers_.emplace(name, std::move(handler)).second)
        throw std::invalid_argument("duplicate command handler: " + name);
}

CommandResult CommandDispatcher::dispatch(const ControlCommand& command) const {
    const auto it = handlers_.find(command.name);
    if (it == handlers_.end()) return CommandResult::failure("unknown command '" + command.name + "'");
    try {
        return it->second->execute(command.params);
    } catch (const std::exception& e) {
        // Handlers validate their input, but a bad payload must never take the device down.
        return CommandResult::failure(std::string("command failed: ") + e.what());
    }
}

std::vector<std::string> CommandDispatcher::commandNames() const {
    std::vector<std::string> names;
    for (const auto& [name, _] : handlers_) names.push_back(name);
    return names;
}

}  // namespace gmsl
