#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace gmsl {

/// Wire format (MQTT payload):
///   {"id": "req-42", "command": "set_fps", "params": {"fps": 25}}
/// "id", "params" and "deviceId" (who the command is for, on a topic several devices share)
/// are optional.
struct ControlCommand {
    std::string requestId;
    std::string name;
    nlohmann::json params = nlohmann::json::object();
    std::string deviceId;  // empty: for whoever receives it
};

struct CommandResult {
    bool ok{false};
    std::string message;
    nlohmann::json data = nlohmann::json::object();

    static CommandResult success(std::string msg, nlohmann::json data = nlohmann::json::object()) {
        return {true, std::move(msg), std::move(data)};
    }
    static CommandResult failure(std::string msg) { return {false, std::move(msg), nlohmann::json::object()}; }
};

/// Limits on untrusted command payloads (MQTT, REST). Real commands are a few
/// hundred bytes and three levels deep.
inline constexpr std::size_t kMaxCommandBytes = 64 * 1024;
inline constexpr std::size_t kMaxCommandDepth = 32;

/// Returns the command or a human-readable parse error.
std::variant<ControlCommand, std::string> parseControlCommand(std::string_view payload);

/// {"id":..., "command":..., "ok":..., "message":..., "data":...}
nlohmann::json toAckJson(const ControlCommand& cmd, const CommandResult& result);

/// Serialized ack. Never throws, whatever bytes the rejected payload contained.
std::string toAckPayload(const ControlCommand& cmd, const CommandResult& result);

/// One command = one handler class (Open/Closed: new commands are added by
/// registering a handler, not by editing a switch statement).
class ICommandHandler {
public:
    virtual ~ICommandHandler() = default;
    virtual CommandResult execute(const nlohmann::json& params) = 0;
    virtual std::string description() const = 0;
};

/// Transport-agnostic: MQTT today, could equally be fed by HTTP or a CLI.
class CommandDispatcher {
public:
    void registerHandler(const std::string& name, std::unique_ptr<ICommandHandler> handler);
    CommandResult dispatch(const ControlCommand& command) const;
    std::vector<std::string> commandNames() const;

private:
    std::map<std::string, std::unique_ptr<ICommandHandler>> handlers_;
};

}  // namespace gmsl
