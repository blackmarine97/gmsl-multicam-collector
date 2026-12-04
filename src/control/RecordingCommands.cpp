#include "control/RecordingCommands.hpp"

#include <cmath>
#include <functional>
#include <optional>

namespace gmsl {
namespace {

/// Reads a required numeric parameter; nullopt when absent or not a number.
std::optional<double> numberParam(const nlohmann::json& params, const char* key) {
    const auto it = params.find(key);
    if (it == params.end() || !it->is_number()) return std::nullopt;
    return it->get<double>();
}

class StartRecording final : public ICommandHandler {
public:
    explicit StartRecording(IRecordingControl& c) : control_(c) {}
    CommandResult execute(const nlohmann::json&) override {
        control_.startRecording();
        return CommandResult::success("recording started");
    }
    std::string description() const override { return "start writing video/sensor segments"; }

private:
    IRecordingControl& control_;
};

class StopRecording final : public ICommandHandler {
public:
    explicit StopRecording(IRecordingControl& c) : control_(c) {}
    CommandResult execute(const nlohmann::json&) override {
        control_.stopRecording();
        return CommandResult::success("recording stopped");
    }
    std::string description() const override { return "close current segments, keep capturing"; }

private:
    IRecordingControl& control_;
};

/// Generic "one numeric parameter -> setter returning an error string" handler.
class NumericSetter final : public ICommandHandler {
public:
    NumericSetter(const char* key, std::string description, std::function<std::string(double)> setter)
        : key_(key), description_(std::move(description)), setter_(std::move(setter)) {}

    CommandResult execute(const nlohmann::json& params) override {
        const auto value = numberParam(params, key_);
        if (!value) return CommandResult::failure(std::string("missing numeric param '") + key_ + "'");
        if (auto error = setter_(*value); !error.empty()) return CommandResult::failure(error);
        return CommandResult::success("ok", {{key_, *value}});
    }
    std::string description() const override { return description_; }

private:
    const char* key_;
    std::string description_;
    std::function<std::string(double)> setter_;
};

class ForceKeyframe final : public ICommandHandler {
public:
    explicit ForceKeyframe(IRecordingControl& c) : control_(c) {}
    CommandResult execute(const nlohmann::json&) override {
        control_.requestKeyframe();
        return CommandResult::success("IDR requested on all channels");
    }
    std::string description() const override { return "insert an IDR frame on every channel at the same set"; }

private:
    IRecordingControl& control_;
};

class ReportStatus final : public ICommandHandler {
public:
    explicit ReportStatus(IRecordingControl& c) : control_(c) {}
    CommandResult execute(const nlohmann::json&) override {
        control_.requestStatusReport();
        return CommandResult::success("status report scheduled");
    }
    std::string description() const override { return "send an HTTP status report now"; }

private:
    IRecordingControl& control_;
};

class Ping final : public ICommandHandler {
public:
    explicit Ping(IRecordingControl& c) : control_(c) {}
    CommandResult execute(const nlohmann::json&) override {
        return CommandResult::success("pong", {{"recording", control_.isRecording()}});
    }
    std::string description() const override { return "liveness check"; }

private:
    IRecordingControl& control_;
};

class Help final : public ICommandHandler {
public:
    explicit Help(const CommandDispatcher& d) : dispatcher_(d) {}
    CommandResult execute(const nlohmann::json&) override {
        return CommandResult::success("available commands", {{"commands", dispatcher_.commandNames()}});
    }
    std::string description() const override { return "list commands"; }

private:
    const CommandDispatcher& dispatcher_;
};

}  // namespace

void registerRecordingCommands(CommandDispatcher& dispatcher, IRecordingControl& control) {
    dispatcher.registerHandler("start_recording", std::make_unique<StartRecording>(control));
    dispatcher.registerHandler("stop_recording", std::make_unique<StopRecording>(control));
    // The assignment's names for the same two commands (video/control <- start/stop).
    dispatcher.registerHandler("start", std::make_unique<StartRecording>(control));
    dispatcher.registerHandler("stop", std::make_unique<StopRecording>(control));
    dispatcher.registerHandler(
        "set_fps", std::make_unique<NumericSetter>("fps", "change capture frame rate (20-30)",
                                                   [&control](double v) { return control.setFrameRate(v); }));
    dispatcher.registerHandler(
        "set_segment_duration",
        std::make_unique<NumericSetter>("seconds", "change file split interval",
                                        [&control](double v) { return control.setSegmentDuration(v); }));
    dispatcher.registerHandler(
        "set_bitrate", std::make_unique<NumericSetter>("kbps", "change encoder bitrate (applies at next segment)",
                                                       [&control](double v) -> std::string {
                                                           // Checked first: casting 1e30 to int is undefined behavior.
                                                           if (v != std::floor(v) || std::fabs(v) > 1e9)
                                                               return "kbps must be an integer";
                                                           return control.setBitrate(static_cast<int>(v));
                                                       }));
    dispatcher.registerHandler("force_keyframe", std::make_unique<ForceKeyframe>(control));
    dispatcher.registerHandler("report_status", std::make_unique<ReportStatus>(control));
    dispatcher.registerHandler("ping", std::make_unique<Ping>(control));
    dispatcher.registerHandler("help", std::make_unique<Help>(dispatcher));
}

}  // namespace gmsl
