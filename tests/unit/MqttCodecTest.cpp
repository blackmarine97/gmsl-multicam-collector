#include <gtest/gtest.h>

#include "net/MqttCodec.hpp"

using namespace gmsl::mqtt;

namespace {
Packet parseOne(const Bytes& bytes) {
    PacketParser p;
    p.feed(bytes.data(), bytes.size());
    auto packet = p.next();
    EXPECT_TRUE(packet.has_value());
    EXPECT_EQ(p.buffered(), 0u);
    return *packet;
}
}  // namespace

TEST(MqttCodec, RemainingLengthBoundaries) {
    // Values and encodings from MQTT 3.1.1 spec, table 2.4.
    const std::vector<std::pair<std::size_t, Bytes>> cases = {
        {0, {0x00}},
        {127, {0x7F}},
        {128, {0x80, 0x01}},
        {16'383, {0xFF, 0x7F}},
        {16'384, {0x80, 0x80, 0x01}},
        {2'097'151, {0xFF, 0xFF, 0x7F}},
        {2'097'152, {0x80, 0x80, 0x80, 0x01}},
        {268'435'455, {0xFF, 0xFF, 0xFF, 0x7F}},
    };
    for (const auto& [value, expected] : cases) {
        Bytes out;
        appendRemainingLength(out, value);
        EXPECT_EQ(out, expected) << value;
    }
    Bytes out;
    EXPECT_THROW(appendRemainingLength(out, kMaxRemainingLength + 1), ProtocolError);
}

TEST(MqttCodec, ConnectMatchesSpecLayout) {
    ConnectOptions o;
    o.clientId = "dev";
    o.keepAliveSec = 60;
    const Bytes expected = {0x10, 15,                                 // CONNECT, remaining length
                            0x00, 0x04, 'M', 'Q', 'T', 'T', 0x04,     // protocol name + level 4
                            0x02,                                     // flags: clean session
                            0x00, 0x3C,                               // keep alive 60
                            0x00, 0x03, 'd', 'e', 'v'};               // client id
    EXPECT_EQ(encodeConnect(o), expected);
}

TEST(MqttCodec, ConnectWithWillAndCredentialsRoundTrips) {
    ConnectOptions o;
    o.clientId = "gmsl-sim-01";
    o.keepAliveSec = 30;
    o.will = Will{"gmsl/gmsl-sim-01/online", "false", 1, true};
    o.username = "user";
    o.password = "secret";
    const auto decoded = decodeConnect(parseOne(encodeConnect(o)));
    EXPECT_EQ(decoded.clientId, o.clientId);
    EXPECT_EQ(decoded.keepAliveSec, 30);
    ASSERT_TRUE(decoded.will);
    EXPECT_EQ(decoded.will->topic, o.will->topic);
    EXPECT_EQ(decoded.will->payload, "false");
    EXPECT_EQ(decoded.will->qos, 1);
    EXPECT_TRUE(decoded.will->retain);
    EXPECT_EQ(decoded.username.value(), "user");
    EXPECT_EQ(decoded.password.value(), "secret");
}

TEST(MqttCodec, PublishQos0AndQos1RoundTrip) {
    for (std::uint8_t qos : {0, 1}) {
        PublishMessage m{"gmsl/dev/cmd", R"({"command":"ping"})", qos, qos == 1, 42};
        const auto d = decodePublish(parseOne(encodePublish(m)));
        EXPECT_EQ(d.topic, m.topic);
        EXPECT_EQ(d.payload, m.payload);
        EXPECT_EQ(d.qos, qos);
        EXPECT_EQ(d.retain, m.retain);
        EXPECT_EQ(d.packetId, qos ? 42 : 0);
    }
}

TEST(MqttCodec, SubscribeUsesMandatoryFlagsAndRoundTrips) {
    const Bytes b = encodeSubscribe(7, "gmsl/+/cmd", 1);
    EXPECT_EQ(b[0], 0x82) << "SUBSCRIBE fixed header flags must be 0010";
    const auto req = decodeSubscribe(parseOne(b));
    EXPECT_EQ(req.packetId, 7);
    ASSERT_EQ(req.topics.size(), 1u);
    EXPECT_EQ(req.topics[0].first, "gmsl/+/cmd");
    EXPECT_EQ(req.topics[0].second, 1);

    std::uint16_t id = 0;
    EXPECT_EQ(decodeSubAck(parseOne(encodeSubAck(7, {1})), id), std::vector<std::uint8_t>{1});
    EXPECT_EQ(id, 7);
}

TEST(MqttCodec, ParserHandlesByteByByteAndCoalescedInput) {
    Bytes stream = encodePublish({"a/b", std::string(300, 'x'), 0, false, 0});  // 2-byte length
    const Bytes ping = encodePingResp();
    stream.insert(stream.end(), ping.begin(), ping.end());

    PacketParser p;
    std::vector<PacketType> types;
    for (auto byte : stream) {
        p.feed(&byte, 1);
        while (auto pkt = p.next()) types.push_back(pkt->type);
    }
    EXPECT_EQ(types, (std::vector<PacketType>{PacketType::Publish, PacketType::PingResp}));
}

TEST(MqttCodec, ParserRejectsMalformedLength) {
    PacketParser p;
    const Bytes bad = {0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    p.feed(bad.data(), bad.size());
    EXPECT_THROW(p.next(), ProtocolError);
}

/// Regression: the 64 KB command limit was checked only after the whole message, up to
/// 256 MB, had been collected in memory.
TEST(MqttCodec, OversizedPublishIsCutAndTheStreamGoesOn) {
    PublishMessage big;
    big.topic = "video/control";
    big.payload.assign(3 * 1024 * 1024, 'x');
    big.qos = 1;
    big.packetId = 7;
    Bytes stream = encodePublish(big);
    const Bytes ping = encodePingResp();
    stream.insert(stream.end(), ping.begin(), ping.end());
    for (const std::size_t chunk : {std::size_t{4096}, std::size_t{1'000'003}, stream.size()}) {
        PacketParser p;
        std::vector<Packet> packets;
        std::size_t most = 0;
        for (std::size_t at = 0; at < stream.size(); at += chunk) {
            p.feed(stream.data() + at, std::min(chunk, stream.size() - at));
            while (auto pkt = p.next()) packets.push_back(std::move(*pkt));
            most = std::max(most, p.buffered());
        }
        ASSERT_EQ(packets.size(), 2u) << chunk;
        const auto msg = decodePublish(packets[0]);
        EXPECT_EQ(msg.topic, "video/control");
        EXPECT_EQ(msg.packetId, 7) << "it can still be acknowledged";
        EXPECT_GT(msg.payload.size(), 64u * 1024) << "still over the command limit, so it is refused";
        EXPECT_EQ(packets[1].type, PacketType::PingResp);
        EXPECT_LE(most, std::max(chunk, kMaxIncomingBytes + 8)) << "never holds the whole message";
        EXPECT_EQ(p.buffered(), 0u);
    }
}

TEST(MqttCodec, OversizedPacketsOfOtherTypesAreAProtocolError) {
    PacketParser p;
    const Bytes subAck = {0x90, 0xFF, 0xFF, 0xFF, 0x7F};
    p.feed(subAck.data(), subAck.size());
    EXPECT_THROW(p.next(), ProtocolError);
}

TEST(MqttCodec, TruncatedBodyThrows) {
    Packet p{PacketType::Publish, 0, {0x00, 0x10, 'a'}};  // says 16-byte topic, has 1
    EXPECT_THROW(decodePublish(p), ProtocolError);
}

TEST(MqttCodec, ConnAckReturnCode) {
    EXPECT_EQ(decodeConnAck(parseOne(encodeConnAck(false, 0))), 0);
    EXPECT_EQ(decodeConnAck(parseOne(encodeConnAck(false, 5))), 5);
}

TEST(MqttTopic, WildcardMatching) {
    EXPECT_TRUE(topicMatches("gmsl/dev/cmd", "gmsl/dev/cmd"));
    EXPECT_FALSE(topicMatches("gmsl/dev/cmd", "gmsl/dev/cmd/ack"));
    EXPECT_TRUE(topicMatches("gmsl/+/cmd", "gmsl/dev/cmd"));
    EXPECT_FALSE(topicMatches("gmsl/+/cmd", "gmsl/a/b/cmd"));
    EXPECT_TRUE(topicMatches("gmsl/#", "gmsl/dev/cmd/ack"));
    EXPECT_TRUE(topicMatches("gmsl/#", "gmsl"));
    EXPECT_FALSE(topicMatches("gmsl/+", "gmsl"));
    EXPECT_TRUE(topicMatches("#", "anything/at/all"));
}
