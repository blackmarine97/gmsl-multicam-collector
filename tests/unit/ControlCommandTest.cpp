#include <gtest/gtest.h>

#include "control/ControlCommand.hpp"
#include "control/FaultCommands.hpp"
#include "control/RecordingCommands.hpp"
#include "net/MqttControlChannel.hpp"

using namespace gmsl;

TEST(SharedControlTopic, BareWordsBecomeCommands) {
    EXPECT_EQ(nlohmann::json::parse(normalizeSharedCommand("start")), (nlohmann::json{{"command", "start"}}));
    EXPECT_EQ(nlohmann::json::parse(normalizeSharedCommand(" \"stop\"\n")), (nlohmann::json{{"command", "stop"}}));
    const std::string json = R"({"command":"set_fps","params":{"fps":25}})";
    EXPECT_EQ(normalizeSharedCommand(json), json) << "JSON passes through untouched";
    EXPECT_EQ(normalizeSharedCommand("st op"), "st op") << "not a single word: left for the parser to reject";
    EXPECT_EQ(normalizeSharedCommand(""), "");
}

TEST(SharedControlTopic, CommandsMayNameTheirDevice) {
    const auto named = parseControlCommand(R"({"command":"stop","deviceId":"rig3"})");
    EXPECT_EQ(std::get<ControlCommand>(named).deviceId, "rig3");
    EXPECT_EQ(std::get<ControlCommand>(parseControlCommand(R"({"command":"stop"})")).deviceId, "");
    EXPECT_TRUE(std::holds_alternative<std::string>(parseControlCommand(R"({"command":"stop","deviceId":7})")));
}

namespace {
/// Hand-written fake: records calls, lets tests script rejections.
class FakeControl final : public IRecordingControl {
public:
    void startRecording() override { recording = true; }
    void stopRecording() override { recording = false; }
    bool isRecording() const override { return recording; }
    std::string setFrameRate(double fps) override {
        lastFps = fps;
        return fps > 30 ? "too fast" : "";
    }
    std::string setSegmentDuration(double s) override {
        lastSegment = s;
        return "";
    }
    std::string setBitrate(int kbps) override {
        lastBitrate = kbps;
        return "";
    }
    void requestKeyframe() override { ++keyframes; }
    void requestStatusReport() override { ++reports; }

    bool recording{true};
    double lastFps{0}, lastSegment{0};
    int lastBitrate{0}, keyframes{0}, reports{0};
};

ControlCommand parseOk(const std::string& payload) {
    auto r = parseControlCommand(payload);
    EXPECT_TRUE(std::holds_alternative<ControlCommand>(r)) << payload;
    return std::get<ControlCommand>(r);
}
}  // namespace

TEST(ControlCommandParse, AcceptsFullAndMinimalForms) {
    auto c = parseOk(R"({"id":"r1","command":"set_fps","params":{"fps":25}})");
    EXPECT_EQ(c.requestId, "r1");
    EXPECT_EQ(c.name, "set_fps");
    EXPECT_EQ(c.params.at("fps"), 25);

    auto m = parseOk(R"({"command":"ping"})");
    EXPECT_TRUE(m.requestId.empty());
    EXPECT_TRUE(m.params.is_object());

    EXPECT_EQ(parseOk(R"({"id":7,"command":"ping"})").requestId, "7");
}

TEST(ControlCommandParse, RejectsMalformedInput) {
    for (const char* bad : {"not json", "[]", "{}", R"({"command":""})", R"({"command":5})",
                            R"({"command":"x","params":[1]})", R"({"command":"x","id":{}})"}) {
        EXPECT_TRUE(std::holds_alternative<std::string>(parseControlCommand(bad))) << bad;
    }
}

TEST(CommandDispatcher, RoutesToHandlersAndValidatesParams) {
    FakeControl control;
    CommandDispatcher d;
    registerRecordingCommands(d, control);

    EXPECT_TRUE(d.dispatch({"", "stop_recording", {}}).ok);
    EXPECT_FALSE(control.recording);
    EXPECT_TRUE(d.dispatch({"", "start_recording", {}}).ok);
    EXPECT_TRUE(control.recording);
    EXPECT_TRUE(d.dispatch({"", "stop", {}}).ok) << "the assignment's name for stop_recording";
    EXPECT_FALSE(control.recording);
    EXPECT_TRUE(d.dispatch({"", "start", {}}).ok);
    EXPECT_TRUE(control.recording);

    EXPECT_TRUE(d.dispatch({"", "set_fps", {{"fps", 25}}}).ok);
    EXPECT_DOUBLE_EQ(control.lastFps, 25);
    const auto tooFast = d.dispatch({"", "set_fps", {{"fps", 60}}});
    EXPECT_FALSE(tooFast.ok);
    EXPECT_EQ(tooFast.message, "too fast");
    EXPECT_FALSE(d.dispatch({"", "set_fps", {{"fps", "25"}}}).ok) << "string is not a number";
    EXPECT_FALSE(d.dispatch({"", "set_fps", nlohmann::json::object()}).ok);

    EXPECT_TRUE(d.dispatch({"", "set_segment_duration", {{"seconds", 30}}}).ok);
    EXPECT_DOUBLE_EQ(control.lastSegment, 30);
    EXPECT_TRUE(d.dispatch({"", "set_bitrate", {{"kbps", 6000}}}).ok);
    EXPECT_EQ(control.lastBitrate, 6000);
    EXPECT_TRUE(d.dispatch({"", "force_keyframe", {}}).ok);
    EXPECT_EQ(control.keyframes, 1);
    EXPECT_TRUE(d.dispatch({"", "report_status", {}}).ok);
    EXPECT_EQ(control.reports, 1);

    const auto pong = d.dispatch({"", "ping", {}});
    EXPECT_TRUE(pong.ok);
    EXPECT_EQ(pong.data.at("recording"), true);
    EXPECT_GE(d.dispatch({"", "help", {}}).data.at("commands").size(), 9u);
}

TEST(CommandDispatcher, UnknownCommandAndThrowingHandlerAreContained) {
    struct Throwing final : ICommandHandler {
        CommandResult execute(const nlohmann::json&) override { throw std::runtime_error("boom"); }
        std::string description() const override { return ""; }
    };
    CommandDispatcher d;
    d.registerHandler("explode", std::make_unique<Throwing>());
    EXPECT_FALSE(d.dispatch({"", "nope", {}}).ok);
    const auto r = d.dispatch({"", "explode", {}});
    EXPECT_FALSE(r.ok);
    EXPECT_NE(r.message.find("boom"), std::string::npos);
    EXPECT_THROW(d.registerHandler("explode", std::make_unique<Throwing>()), std::invalid_argument);
}

TEST(ControlCommand, AckJsonContainsCorrelationId) {
    const auto ack = toAckJson({"req-9", "ping", {}}, CommandResult::success("pong"));
    EXPECT_EQ(ack.at("id"), "req-9");
    EXPECT_EQ(ack.at("command"), "ping");
    EXPECT_EQ(ack.at("ok"), true);
}

/// Regression: these escaped parseControlCommand / the ack serializer as
/// exceptions, so the sender never received any reply.
TEST(ControlCommandParse, HostilePayloadsAlwaysYieldASerializableError) {
    for (const char* bad : {R"({"command":"x","params":{"v":1e400}})", "{\"command\":\"\xff\"}", "\xff", R"({"id":1e400,"command":"x"})"}) {
        const auto parsed = parseControlCommand(bad);
        ASSERT_TRUE(std::holds_alternative<std::string>(parsed)) << bad;
        ControlCommand cmd;
        cmd.name = "<invalid>";
        const auto payload = toAckPayload(cmd, CommandResult::failure(std::get<std::string>(parsed)));
        EXPECT_EQ(nlohmann::json::parse(payload).at("ok"), false) << bad;
    }
}

/// Copying a parsed json value recurses per nesting level; a deep payload would
/// overflow the MQTT thread's stack. Rejected before parsing.
TEST(ControlCommandParse, DeepOrHugePayloadsAreRejectedBeforeParsing) {
    const std::string deep = R"({"command":"x","params":{"a":)" + std::string(1000, '[') + std::string(1000, ']') + "}}";
    const auto parsed = parseControlCommand(deep);
    ASSERT_TRUE(std::holds_alternative<std::string>(parsed));
    EXPECT_NE(std::get<std::string>(parsed).find("nested deeper"), std::string::npos);

    const std::string huge = R"({"command":"x","params":{"a":")" + std::string(kMaxCommandBytes, 'a') + R"("}})";
    EXPECT_TRUE(std::holds_alternative<std::string>(parseControlCommand(huge)));

    // Brackets inside strings do not count; ordinary nesting passes.
    EXPECT_TRUE(std::holds_alternative<ControlCommand>(
        parseControlCommand(R"({"command":"x","params":{"note":"[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[","a":{"b":[1]}}})")));
}

TEST(CommandDispatcher, LinkFailureChannelIsNotTruncated) {
    struct Faults final : IFaultControl {
        int lastChannel = -1;
        std::string injectLinkFailure(int channel, double) override {
            lastChannel = channel;
            return {};
        }
    } faults;
    CommandDispatcher d;
    registerFaultCommands(d, faults);
    for (const auto& ch : {nlohmann::json(4294967296LL), nlohmann::json(-1), nlohmann::json(18446744073709551615ULL)}) {
        EXPECT_FALSE(d.dispatch({"", "inject_link_failure", {{"channel", ch}, {"seconds", 1}}}).ok) << ch;
        EXPECT_EQ(faults.lastChannel, -1) << "must not reach channel 0: " << ch;
    }
    EXPECT_TRUE(d.dispatch({"", "inject_link_failure", {{"channel", 2}, {"seconds", 1}}}).ok);
    EXPECT_EQ(faults.lastChannel, 2);
}

TEST(CommandDispatcher, BitrateMustBeAnIntegerInIntRange) {
    FakeControl control;
    CommandDispatcher d;
    registerRecordingCommands(d, control);
    for (double kbps : {1e30, -1e30, 5000.9}) {
        EXPECT_FALSE(d.dispatch({"", "set_bitrate", {{"kbps", kbps}}}).ok) << kbps;
        EXPECT_EQ(control.lastBitrate, 0) << "must not reach the controller: " << kbps;
    }
}
