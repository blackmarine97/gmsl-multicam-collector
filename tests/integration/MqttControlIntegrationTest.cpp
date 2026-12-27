#include <gtest/gtest.h>

#include <filesystem>
#include <thread>

#include "app/Application.hpp"
#include "net/MqttClient.hpp"
#include "net/MqttControlChannel.hpp"
#include "support/FakeMqttBroker.hpp"

using namespace gmsl;
using namespace std::chrono_literals;

namespace {
mqtt::ClientConfig clientConfig(std::uint16_t port) {
    mqtt::ClientConfig c;
    c.host = "127.0.0.1";
    c.port = port;
    c.connect.clientId = "dev1";
    c.connect.keepAliveSec = 2;
    c.reconnectMin = 50ms;
    c.reconnectMax = 200ms;
    return c;
}

struct EchoHandler final : ICommandHandler {
    std::atomic<int> calls{0};
    CommandResult execute(const nlohmann::json& p) override {
        ++calls;
        return CommandResult::success("echo", p);
    }
    std::string description() const override { return "echo"; }
};
}  // namespace

TEST(MqttControlIntegration, CommandRoundTripWithAck) {
    test::FakeMqttBroker broker;
    mqtt::Client client(clientConfig(broker.port()));
    CommandDispatcher dispatcher;
    auto handler = std::make_unique<EchoHandler>();
    EchoHandler* echo = handler.get();
    dispatcher.registerHandler("echo", std::move(handler));
    MqttControlChannel channel(client, dispatcher, "dev1");
    channel.attach();
    client.start();

    ASSERT_TRUE(broker.waitForSubscription("gmsl/dev1/cmd", 3s));
    const auto online = broker.waitForPublish("gmsl/dev1/online", 2s);
    ASSERT_TRUE(online);
    EXPECT_EQ(online->payload, "true");
    EXPECT_TRUE(online->retain);

    ASSERT_TRUE(broker.publishToClient("gmsl/dev1/cmd", R"({"id":"r1","command":"echo","params":{"v":3}})"));
    const auto ack = broker.waitForPublish("gmsl/dev1/cmd/ack", 2s);
    ASSERT_TRUE(ack);
    const auto j = nlohmann::json::parse(ack->payload);
    EXPECT_EQ(j["id"], "r1");
    EXPECT_EQ(j["ok"], true);
    EXPECT_EQ(j["data"]["v"], 3);
    EXPECT_EQ(echo->calls.load(), 1);

    // Garbage payload is answered with an error ack, not dropped silently.
    ASSERT_TRUE(broker.publishToClient("gmsl/dev1/cmd", "{oops"));
    const auto nack = broker.waitForPublish("gmsl/dev1/cmd/ack", 2s);
    ASSERT_TRUE(nack);
    EXPECT_EQ(nlohmann::json::parse(nack->payload)["ok"], false);
    EXPECT_EQ(channel.commandsRejected(), 1u);

    // Regression: these two used to get no reply at all.
    for (const char* hostile : {R"({"id":"big","command":"echo","params":{"v":1e400}})", "{\"id\":\"\xff\",\"command\":\"echo\"}"}) {
        ASSERT_TRUE(broker.publishToClient("gmsl/dev1/cmd", hostile));
        const auto reply = broker.waitForPublish("gmsl/dev1/cmd/ack", 2s);
        ASSERT_TRUE(reply) << hostile;
        EXPECT_EQ(nlohmann::json::parse(reply->payload)["ok"], false);
    }
    EXPECT_EQ(echo->calls.load(), 1);

    const auto connect = broker.lastConnect();
    ASSERT_TRUE(connect);
    EXPECT_EQ(connect->clientId, "dev1");
    client.stop();
}

/// Regression: a "stop" stored by the broker was carried out at every connect, so each
/// recording ended right after its start.
TEST(MqttControlIntegration, StoredCommandsAreIgnored) {
    test::FakeMqttBroker broker;
    mqtt::Client client(clientConfig(broker.port()));
    CommandDispatcher dispatcher;
    auto handler = std::make_unique<EchoHandler>();
    EchoHandler* echo = handler.get();
    dispatcher.registerHandler("echo", std::move(handler));
    MqttControlChannel channel(client, dispatcher, "dev1", {"video/control", "video/status"});
    channel.attach();
    client.start();
    ASSERT_TRUE(broker.waitForSubscription("video/control", 3s));

    ASSERT_TRUE(broker.publishToClient("video/control", "echo", /*retained*/ true));
    ASSERT_TRUE(broker.publishToClient("gmsl/dev1/cmd", R"({"command":"echo"})", /*retained*/ true));
    ASSERT_TRUE(broker.publishToClient("video/control", R"({"id":"live","command":"echo"})"));
    const auto ack = broker.waitForPublish("video/control/ack", 2s);
    ASSERT_TRUE(ack);
    EXPECT_EQ(nlohmann::json::parse(ack->payload)["id"], "live") << "the stored ones are not even answered";
    EXPECT_EQ(echo->calls.load(), 1);
    client.stop();
}

/// Regression: a clean DISCONNECT discards the Will, which left the retained
/// online flag at "true" forever after a graceful shutdown.
TEST(MqttControlIntegration, GracefulStopAnnouncesOffline) {
    test::FakeMqttBroker broker;
    AppConfig cfg;
    cfg.deviceId = "rig2";
    cfg.outputDir = (std::filesystem::temp_directory_path() / "gmsl_mqtt_offline_it").string();
    std::filesystem::remove_all(cfg.outputDir);
    cfg.video.width = 320;
    cfg.video.height = 240;
    cfg.video.encoderThreads = 1;
    cfg.status.enabled = false;
    cfg.mqtt.host = "127.0.0.1";
    cfg.mqtt.port = broker.port();
    Application app(cfg);
    app.start();
    const auto online = broker.waitForPublish("gmsl/rig2/online", 3s);
    ASSERT_TRUE(online);
    EXPECT_EQ(online->payload, "true");
    app.stop();
    const auto offline = broker.waitForPublish("gmsl/rig2/online", 2s);
    ASSERT_TRUE(offline);
    EXPECT_EQ(offline->payload, "false");
    EXPECT_TRUE(offline->retain);
}

/// Regression: a bad preset used to run "successfully" while recording nothing.
TEST(ApplicationStartup, InvalidEncoderSettingsFailImmediately) {
    AppConfig cfg;
    cfg.outputDir = (std::filesystem::temp_directory_path() / "gmsl_bad_preset_it").string();
    cfg.video.preset = "warp";
    cfg.status.enabled = false;
    cfg.mqtt.enabled = false;
    EXPECT_THROW(Application app(cfg), std::invalid_argument);
}

TEST(MqttControlIntegration, ReconnectsAndResubscribesAfterConnectionLoss) {
    test::FakeMqttBroker broker;
    mqtt::Client client(clientConfig(broker.port()));
    client.subscribe("gmsl/dev1/cmd");
    std::atomic<int> received{0};
    client.onMessage([&](const mqtt::PublishMessage&) { ++received; });
    client.start();
    ASSERT_TRUE(broker.waitForSubscription("gmsl/dev1/cmd", 3s));

    broker.dropClient();
    // Wait for the second session.
    for (int i = 0; i < 100 && broker.connectCount() < 2; ++i) std::this_thread::sleep_for(20ms);
    EXPECT_EQ(broker.connectCount(), 2);
    ASSERT_TRUE(broker.waitForSubscription("gmsl/dev1/cmd", 3s)) << "subscription restored";
    for (int i = 0; i < 100 && !client.isConnected(); ++i) std::this_thread::sleep_for(10ms);
    ASSERT_TRUE(broker.publishToClient("gmsl/dev1/cmd", R"({"command":"ping"})"));
    for (int i = 0; i < 100 && received.load() == 0; ++i) std::this_thread::sleep_for(10ms);
    EXPECT_EQ(received.load(), 1);
    client.stop();
}

TEST(MqttControlIntegration, KeepAlivePingsAreSent) {
    test::FakeMqttBroker broker;
    auto cfg = clientConfig(broker.port());
    cfg.connect.keepAliveSec = 1;  // ping after ~0.5 s idle
    mqtt::Client client(cfg);
    client.start();
    std::this_thread::sleep_for(2500ms);
    EXPECT_TRUE(client.isConnected()) << "PINGRESP keeps the session alive";
    EXPECT_EQ(broker.connectCount(), 1) << "no reconnect needed";
    client.stop();
}

/// A peer that accepts the connection and then stops reading (a host that vanished
/// without a reset) must not block the sender forever.
TEST(TcpSocketSend, PeerThatStopsReadingTimesOut) {
    net::TcpListener listener;
    auto sender = net::TcpSocket::connect("127.0.0.1", listener.port(), 1s);
    auto peer = listener.accept(1s);  // accepted, never read
    ASSERT_TRUE(peer);
    sender.setSendTimeout(200ms);
    const std::vector<std::uint8_t> big(64 * 1024 * 1024);  // far beyond both socket buffers
    const auto start = std::chrono::steady_clock::now();
    try {
        sender.sendAll(big.data(), big.size());
        FAIL() << "send of 64 MB to a peer that never reads completed";
    } catch (const std::runtime_error& e) {
        EXPECT_NE(std::string(e.what()).find("timed out"), std::string::npos) << e.what();
    }
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
}

/// Regular publishes must not stand in for pings: they prove nothing about the broker.
/// A broker that stops answering is noticed and the client reconnects.
TEST(MqttControlIntegration, SilentBrokerIsDetectedWhilePublishing) {
    test::FakeMqttBroker broker;
    auto cfg = clientConfig(broker.port());
    cfg.connect.keepAliveSec = 1;
    mqtt::Client client(cfg);
    client.start();
    for (int i = 0; i < 100 && !client.isConnected(); ++i) std::this_thread::sleep_for(10ms);
    ASSERT_TRUE(client.isConnected());
    broker.setAnswerPings(false);

    // Publish every 100 ms, far more often than keepAlive / 2.
    for (int i = 0; i < 40 && broker.connectCount() < 2; ++i) {
        client.publish("gmsl/dev1/status", "{}");
        std::this_thread::sleep_for(100ms);
    }
    EXPECT_GE(broker.pingCount(), 1) << "PINGREQ is sent even while publishing";
    EXPECT_GE(broker.connectCount(), 2) << "an unanswered ping ends the session and the client reconnects";
    client.stop();
}

TEST(MqttControlIntegration, CommandsAreRefusedDuringShutdown) {
    test::FakeMqttBroker broker;
    mqtt::Client client(clientConfig(broker.port()));
    CommandDispatcher dispatcher;
    struct Count final : ICommandHandler {
        explicit Count(std::atomic<int>& n) : calls(n) {}
        CommandResult execute(const nlohmann::json&) override { return ++calls, CommandResult::success("done"); }
        std::string description() const override { return ""; }
        std::atomic<int>& calls;
    };
    std::atomic<int> calls{0};
    dispatcher.registerHandler("start", std::make_unique<Count>(calls));
    MqttControlChannel channel(client, dispatcher, "dev1");
    channel.attach();
    client.start();
    ASSERT_TRUE(broker.waitForSubscription("video/control", 3s));

    channel.refuseCommands();
    EXPECT_TRUE(broker.publishToClient("video/control", "start"));
    const auto ack = broker.waitForPublish("video/control/ack", 2s);
    ASSERT_TRUE(ack) << "refused, not ignored";
    EXPECT_EQ(nlohmann::json::parse(ack->payload)["ok"], false);
    EXPECT_EQ(calls, 0);
    client.stop();
}

/// The assignment's topics: status published on video/status, start/stop accepted on video/control.
TEST(MqttControlIntegration, SharedTopicsCarryStatusAndStartStop) {
    test::FakeMqttBroker broker;
    AppConfig cfg;
    cfg.deviceId = "rig3";
    cfg.outputDir = (std::filesystem::temp_directory_path() / "gmsl_mqtt_shared_it").string();
    std::filesystem::remove_all(cfg.outputDir);
    cfg.video.width = 320;
    cfg.video.height = 240;
    cfg.video.encoderThreads = 1;
    cfg.status.enabled = false;
    cfg.mqtt.host = "127.0.0.1";
    cfg.mqtt.port = broker.port();
    cfg.mqtt.statusIntervalSec = 0.3;

    Application app(cfg);
    app.start();
    ASSERT_TRUE(broker.waitForSubscription("video/control", 3s));

    const auto status = broker.waitForPublish("video/status", 3s);
    ASSERT_TRUE(status);
    EXPECT_TRUE(status->retain) << "a new subscriber gets the latest status at once";
    const auto doc = nlohmann::json::parse(status->payload);
    EXPECT_EQ(doc["deviceId"], "rig3");
    EXPECT_EQ(doc["channel_status"].size(), 4u);
    EXPECT_TRUE(doc["sync_status"].contains("locked"));

    auto send = [&](const std::string& payload) {
        EXPECT_TRUE(broker.publishToClient("video/control", payload));
        auto ack = broker.waitForPublish("video/control/ack", 2s);
        return ack ? nlohmann::json::parse(ack->payload) : nlohmann::json();
    };
    EXPECT_EQ(send("stop")["ok"], true) << "a bare word is enough";
    EXPECT_FALSE(app.control().isRecording());
    EXPECT_EQ(send(R"({"command":"start"})")["ok"], true);
    EXPECT_TRUE(app.control().isRecording());
    EXPECT_EQ(send("launch")["ok"], false);

    // POST /control names the device: the others on the topic neither obey nor answer.
    EXPECT_TRUE(send(R"({"command":"stop","deviceId":"another-rig"})").is_null());
    EXPECT_TRUE(app.control().isRecording());
    EXPECT_EQ(send(R"({"command":"stop","deviceId":"rig3"})")["ok"], true);
    EXPECT_FALSE(app.control().isRecording());
    EXPECT_GE(app.status()["control"]["statusPublished"].get<int>(), 1);
    EXPECT_EQ(send("start")["ok"], true);
    app.stop();

    // What the broker retains after a clean stop: the last status says idle.
    std::string lastState;
    while (const auto m = broker.waitForPublish("video/status", 200ms))
        lastState = nlohmann::json::parse(m->payload)["state"].get<std::string>();
    EXPECT_EQ(lastState, "idle");
}

/// Full stack: broker -> MQTT -> dispatcher -> RecordingController -> pipeline.
TEST(MqttControlIntegration, RemoteCommandsChangeRunningPipeline) {
    test::FakeMqttBroker broker;
    AppConfig cfg;
    cfg.deviceId = "rig1";
    cfg.outputDir = (std::filesystem::temp_directory_path() / "gmsl_mqtt_it").string();
    std::filesystem::remove_all(cfg.outputDir);
    cfg.video.width = 320;
    cfg.video.height = 240;
    cfg.video.encoderThreads = 1;
    cfg.status.enabled = false;
    cfg.mqtt.host = "127.0.0.1";
    cfg.mqtt.port = broker.port();

    Application app(cfg);
    app.start();
    ASSERT_TRUE(broker.waitForSubscription("gmsl/rig1/cmd", 3s));

    auto send = [&](const std::string& payload) {
        EXPECT_TRUE(broker.publishToClient("gmsl/rig1/cmd", payload));
        auto ack = broker.waitForPublish("gmsl/rig1/cmd/ack", 2s);
        return ack ? nlohmann::json::parse(ack->payload) : nlohmann::json();
    };

    EXPECT_EQ(send(R"({"command":"set_fps","params":{"fps":25}})")["ok"], true);
    EXPECT_EQ(send(R"({"command":"set_fps","params":{"fps":120}})")["ok"], false) << "out of 20..30 range";
    EXPECT_EQ(send(R"({"command":"stop_recording"})")["ok"], true);
    std::this_thread::sleep_for(1000ms);

    const auto status = app.status();
    EXPECT_EQ(status["state"], "idle");
    EXPECT_DOUBLE_EQ(status["video"]["targetFps"].get<double>(), 25.0);
    const double fps = status["video"]["channels"][0]["fps"].get<double>();
    EXPECT_NEAR(fps, 25.0, 2.5) << "trigger rate changed for all cameras";
    EXPECT_EQ(status["control"]["mqttConnected"], true);
    app.stop();
}
