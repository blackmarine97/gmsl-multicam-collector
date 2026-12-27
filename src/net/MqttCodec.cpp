#include "net/MqttCodec.hpp"

#include <algorithm>

namespace gmsl::mqtt {
namespace {

constexpr std::uint8_t kProtocolLevel = 4;  // 3.1.1

std::uint8_t header(PacketType type, std::uint8_t flags = 0) {
    return static_cast<std::uint8_t>((static_cast<std::uint8_t>(type) << 4) | (flags & 0x0F));
}

void appendU16(Bytes& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v >> 8));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void appendString(Bytes& out, const std::string& s) {
    if (s.size() > 0xFFFF) throw ProtocolError("string longer than 65535 bytes");
    appendU16(out, static_cast<std::uint16_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

Bytes frame(std::uint8_t fixedHeader, const Bytes& body) {
    Bytes out;
    out.reserve(body.size() + 5);
    out.push_back(fixedHeader);
    appendRemainingLength(out, body.size());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

/// Bounds-checked reader over a packet body.
class Reader {
public:
    explicit Reader(const Bytes& b) : bytes_(b) {}
    std::uint8_t u8() {
        need(1);
        return bytes_[pos_++];
    }
    std::uint16_t u16() {
        need(2);
        const auto v = static_cast<std::uint16_t>((bytes_[pos_] << 8) | bytes_[pos_ + 1]);
        pos_ += 2;
        return v;
    }
    std::string string() {
        const std::uint16_t len = u16();
        need(len);
        std::string s(bytes_.begin() + static_cast<std::ptrdiff_t>(pos_),
                      bytes_.begin() + static_cast<std::ptrdiff_t>(pos_ + len));
        pos_ += len;
        return s;
    }
    std::string rest() {
        std::string s(bytes_.begin() + static_cast<std::ptrdiff_t>(pos_), bytes_.end());
        pos_ = bytes_.size();
        return s;
    }
    bool atEnd() const { return pos_ >= bytes_.size(); }

private:
    void need(std::size_t n) const {
        if (pos_ + n > bytes_.size()) throw ProtocolError("truncated packet");
    }
    const Bytes& bytes_;
    std::size_t pos_{0};
};

void expectType(const Packet& p, PacketType t) {
    if (p.type != t) throw ProtocolError("unexpected packet type");
}

}  // namespace

void appendRemainingLength(Bytes& out, std::size_t length) {
    if (length > kMaxRemainingLength) throw ProtocolError("remaining length too large");
    do {
        auto byte = static_cast<std::uint8_t>(length % 128);
        length /= 128;
        if (length > 0) byte |= 0x80;
        out.push_back(byte);
    } while (length > 0);
}

Bytes encodeConnect(const ConnectOptions& o) {
    Bytes body;
    appendString(body, "MQTT");
    body.push_back(kProtocolLevel);
    std::uint8_t flags = 0;
    if (o.cleanSession) flags |= 0x02;
    if (o.will) {
        flags |= 0x04;
        flags |= static_cast<std::uint8_t>((o.will->qos & 0x03) << 3);
        if (o.will->retain) flags |= 0x20;
    }
    if (o.password) flags |= 0x40;
    if (o.username) flags |= 0x80;
    body.push_back(flags);
    appendU16(body, o.keepAliveSec);
    appendString(body, o.clientId);
    if (o.will) {
        appendString(body, o.will->topic);
        appendString(body, o.will->payload);
    }
    if (o.username) appendString(body, *o.username);
    if (o.password) appendString(body, *o.password);
    return frame(header(PacketType::Connect), body);
}

Bytes encodeConnAck(bool sessionPresent, std::uint8_t returnCode) {
    return frame(header(PacketType::ConnAck), Bytes{static_cast<std::uint8_t>(sessionPresent ? 1 : 0), returnCode});
}

Bytes encodePublish(const PublishMessage& m) {
    if (m.qos > 1) throw ProtocolError("QoS 2 not supported");
    Bytes body;
    appendString(body, m.topic);
    if (m.qos > 0) appendU16(body, m.packetId);
    body.insert(body.end(), m.payload.begin(), m.payload.end());
    const auto flags = static_cast<std::uint8_t>((m.qos << 1) | (m.retain ? 1 : 0));
    return frame(header(PacketType::Publish, flags), body);
}

Bytes encodePubAck(std::uint16_t packetId) {
    Bytes body;
    appendU16(body, packetId);
    return frame(header(PacketType::PubAck), body);
}

Bytes encodeSubscribe(std::uint16_t packetId, const std::string& topicFilter, std::uint8_t qos) {
    Bytes body;
    appendU16(body, packetId);
    appendString(body, topicFilter);
    body.push_back(qos);
    return frame(header(PacketType::Subscribe, 0x02), body);  // flags MUST be 0010
}

Bytes encodeSubAck(std::uint16_t packetId, const std::vector<std::uint8_t>& codes) {
    Bytes body;
    appendU16(body, packetId);
    body.insert(body.end(), codes.begin(), codes.end());
    return frame(header(PacketType::SubAck), body);
}

Bytes encodePingReq() { return {header(PacketType::PingReq), 0x00}; }
Bytes encodePingResp() { return {header(PacketType::PingResp), 0x00}; }
Bytes encodeDisconnect() { return {header(PacketType::Disconnect), 0x00}; }

ConnectOptions decodeConnect(const Packet& p) {
    expectType(p, PacketType::Connect);
    Reader r(p.body);
    if (r.string() != "MQTT") throw ProtocolError("bad protocol name");
    if (r.u8() != kProtocolLevel) throw ProtocolError("unsupported protocol level");
    const std::uint8_t flags = r.u8();
    ConnectOptions o;
    o.cleanSession = flags & 0x02;
    o.keepAliveSec = r.u16();
    o.clientId = r.string();
    if (flags & 0x04) {
        Will w;
        w.qos = static_cast<std::uint8_t>((flags >> 3) & 0x03);
        w.retain = flags & 0x20;
        w.topic = r.string();
        w.payload = r.string();
        o.will = w;
    }
    if (flags & 0x80) o.username = r.string();
    if (flags & 0x40) o.password = r.string();
    return o;
}

std::uint8_t decodeConnAck(const Packet& p) {
    expectType(p, PacketType::ConnAck);
    Reader r(p.body);
    r.u8();  // session present
    return r.u8();
}

PublishMessage decodePublish(const Packet& p) {
    expectType(p, PacketType::Publish);
    PublishMessage m;
    m.qos = static_cast<std::uint8_t>((p.flags >> 1) & 0x03);
    m.retain = p.flags & 0x01;
    if (m.qos > 2) throw ProtocolError("invalid QoS");
    Reader r(p.body);
    m.topic = r.string();
    if (m.qos > 0) m.packetId = r.u16();
    m.payload = r.rest();
    return m;
}

std::uint16_t decodePubAck(const Packet& p) {
    expectType(p, PacketType::PubAck);
    Reader r(p.body);
    return r.u16();
}

SubscribeRequest decodeSubscribe(const Packet& p) {
    expectType(p, PacketType::Subscribe);
    Reader r(p.body);
    SubscribeRequest req;
    req.packetId = r.u16();
    while (!r.atEnd()) {
        std::string topic = r.string();
        req.topics.emplace_back(std::move(topic), r.u8());
    }
    if (req.topics.empty()) throw ProtocolError("SUBSCRIBE without topics");
    return req;
}

std::vector<std::uint8_t> decodeSubAck(const Packet& p, std::uint16_t& packetId) {
    expectType(p, PacketType::SubAck);
    Reader r(p.body);
    packetId = r.u16();
    std::vector<std::uint8_t> codes;
    while (!r.atEnd()) codes.push_back(r.u8());
    return codes;
}

void PacketParser::feed(const std::uint8_t* data, std::size_t size) {
    const std::size_t skipped = std::min(skip_, size);
    skip_ -= skipped;
    buffer_.insert(buffer_.end(), data + skipped, data + size);
}

std::optional<Packet> PacketParser::next() {
    if (buffer_.size() < 2) return std::nullopt;

    std::size_t length = 0;
    std::size_t multiplier = 1;
    std::size_t pos = 1;
    for (;; ++pos) {
        if (pos > 4) throw ProtocolError("malformed remaining length");
        if (pos >= buffer_.size()) return std::nullopt;  // length bytes not complete yet
        const std::uint8_t byte = buffer_[pos];
        length += static_cast<std::size_t>(byte & 0x7F) * multiplier;
        multiplier *= 128;
        if ((byte & 0x80) == 0) break;
    }
    const std::size_t headerSize = pos + 1;
    const std::uint8_t typeNibble = buffer_[0] >> 4;
    if (typeNibble == 0 || typeNibble == 15) throw ProtocolError("reserved packet type");
    std::size_t dropped = 0;
    if (length > kMaxIncomingBytes) {
        if (static_cast<PacketType>(typeNibble) != PacketType::Publish) throw ProtocolError("packet too large");
        dropped = length - kMaxIncomingBytes;
        length = kMaxIncomingBytes;
    }
    if (buffer_.size() < headerSize + length) return std::nullopt;

    Packet p{static_cast<PacketType>(typeNibble), static_cast<std::uint8_t>(buffer_[0] & 0x0F),
             Bytes(buffer_.begin() + static_cast<std::ptrdiff_t>(headerSize),
                   buffer_.begin() + static_cast<std::ptrdiff_t>(headerSize + length))};
    const std::size_t droppedNow = std::min(dropped, buffer_.size() - headerSize - length);
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(headerSize + length + droppedNow));
    skip_ = dropped - droppedNow;
    return p;
}

bool topicMatches(const std::string& filter, const std::string& topic) {
    std::size_t f = 0;
    std::size_t t = 0;
    while (f < filter.size()) {
        const std::size_t fEnd = std::min(filter.find('/', f), filter.size());
        const std::string level = filter.substr(f, fEnd - f);
        if (level == "#") return true;  // matches the rest, including the parent level
        if (t > topic.size()) return false;
        const std::size_t tEnd = std::min(topic.find('/', t), topic.size());
        if (level != "+" && level != topic.substr(t, tEnd - t)) return false;
        f = fEnd + 1;
        t = tEnd + 1;
    }
    return t > topic.size();
}

}  // namespace gmsl::mqtt
