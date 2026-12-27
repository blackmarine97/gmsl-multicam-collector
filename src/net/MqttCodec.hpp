#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

/// MQTT 3.1.1 wire codec (OASIS spec). Pure functions on byte vectors: no I/O,
/// so every packet layout is unit-tested against the spec byte by byte.
/// Supported: CONNECT/CONNACK, PUBLISH (QoS 0/1), PUBACK, SUBSCRIBE/SUBACK,
/// PINGREQ/PINGRESP, DISCONNECT — exactly what a command-and-control client needs.
namespace gmsl::mqtt {

using Bytes = std::vector<std::uint8_t>;

enum class PacketType : std::uint8_t {
    Connect = 1, ConnAck = 2, Publish = 3, PubAck = 4,
    Subscribe = 8, SubAck = 9, PingReq = 12, PingResp = 13, Disconnect = 14,
};

class ProtocolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct Will {
    std::string topic;
    std::string payload;
    std::uint8_t qos{0};
    bool retain{false};
};

struct ConnectOptions {
    std::string clientId;
    std::uint16_t keepAliveSec{30};
    bool cleanSession{true};
    std::optional<Will> will;
    std::optional<std::string> username;
    std::optional<std::string> password;
};

struct Packet {
    PacketType type;
    std::uint8_t flags;  // low nibble of the fixed header
    Bytes body;          // variable header + payload
};

struct PublishMessage {
    std::string topic;
    std::string payload;
    std::uint8_t qos{0};
    bool retain{false};
    std::uint16_t packetId{0};
};

struct SubscribeRequest {
    std::uint16_t packetId{0};
    std::vector<std::pair<std::string, std::uint8_t>> topics;
};

constexpr std::size_t kMaxRemainingLength = 268'435'455;
/// Most of an incoming packet that is ever held in memory. Well above the largest
/// command (64 KB), so a longer message still arrives as too long, not as a valid one.
constexpr std::size_t kMaxIncomingBytes = 256 * 1024;

void appendRemainingLength(Bytes& out, std::size_t length);

Bytes encodeConnect(const ConnectOptions& options);
Bytes encodeConnAck(bool sessionPresent, std::uint8_t returnCode);
Bytes encodePublish(const PublishMessage& message);
Bytes encodePubAck(std::uint16_t packetId);
Bytes encodeSubscribe(std::uint16_t packetId, const std::string& topicFilter, std::uint8_t qos);
Bytes encodeSubAck(std::uint16_t packetId, const std::vector<std::uint8_t>& returnCodes);
Bytes encodePingReq();
Bytes encodePingResp();
Bytes encodeDisconnect();

ConnectOptions decodeConnect(const Packet& packet);
std::uint8_t decodeConnAck(const Packet& packet);  // return code (0 = accepted)
PublishMessage decodePublish(const Packet& packet);
std::uint16_t decodePubAck(const Packet& packet);
SubscribeRequest decodeSubscribe(const Packet& packet);
std::vector<std::uint8_t> decodeSubAck(const Packet& packet, std::uint16_t& packetId);

/// Incremental framer: feed arbitrary TCP chunks, pull complete packets.
/// A PUBLISH over kMaxIncomingBytes is cut to that size and the rest is dropped as it
/// arrives: anyone who may publish could otherwise make this process buffer 256 MB.
/// The session goes on, since dropping it would only make a retained message come again.
class PacketParser {
public:
    void feed(const std::uint8_t* data, std::size_t size);
    /// Throws ProtocolError on malformed framing.
    std::optional<Packet> next();
    std::size_t buffered() const { return buffer_.size(); }

private:
    Bytes buffer_;
    std::size_t skip_{0};  // bytes of a cut packet still to come
};

/// MQTT topic filter matching with '+' and '#' wildcards.
bool topicMatches(const std::string& filter, const std::string& topic);

}  // namespace gmsl::mqtt
