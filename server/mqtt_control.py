"""Minimal MQTT 3.1.1 client for forwarding control commands (standard library only).

POST /control on the status server turns into one request/ack exchange:

  1. CONNECT, SUBSCRIBE video/control/ack (QoS 1)  -- subscribe first so the ack cannot be missed
  2. PUBLISH video/control (QoS 1) with {"id", "command", "params", "deviceId"}, wait for PUBACK
  3. wait for the ack whose "id" matches, DISCONNECT

video/control is the control topic the assignment names. Every collector on the broker hears
it and only the one named in "deviceId" obeys. MqttSettings.control_topic can hold another
topic, also a per-device one such as gmsl/{deviceId}/cmd.

One short connection per command keeps the server stateless: there is no session
to keep alive or to recover after a broker restart. Only what this exchange needs
is implemented (no QoS 2, no retained or persistent sessions).
"""
from __future__ import annotations

import json
import socket
import ssl
import time
import uuid
from dataclasses import dataclass

# Of a longer packet only this much is kept. An ack is under 1 KB, or up to 64 KB when it
# quotes the command.
MAX_INCOMING_BYTES = 256 << 10

CONNECT, CONNACK, PUBLISH, PUBACK, SUBSCRIBE, SUBACK, PINGRESP, DISCONNECT = 1, 2, 3, 4, 8, 9, 13, 14


class MqttError(Exception):
    """The broker could not be reached or refused the exchange."""


class AckTimeout(Exception):
    """The broker accepted the command but no device answered in time."""


@dataclass(frozen=True)
class MqttSettings:
    host: str
    port: int = 1883
    username: str | None = None
    password: str | None = None
    timeout_sec: float = 5.0
    control_topic: str = "video/control"  # may contain {deviceId}
    tls_ca: str | None = None  # CA certificate file; TLS is used when set


def command_topic(settings: MqttSettings, device_id: str) -> str:
    return settings.control_topic.replace("{deviceId}", device_id)


# --- encoding --------------------------------------------------------------------

def encode_string(text: str) -> bytes:
    data = text.encode()
    return len(data).to_bytes(2, "big") + data


def encode_remaining_length(n: int) -> bytes:
    out = bytearray()
    while True:
        byte, n = n % 128, n // 128
        out.append(byte | (0x80 if n else 0))
        if not n:
            return bytes(out)


def packet(kind: int, flags: int, body: bytes) -> bytes:
    return bytes([(kind << 4) | flags]) + encode_remaining_length(len(body)) + body


def connect_packet(client_id: str, keep_alive: int, username: str | None, password: str | None) -> bytes:
    flags = 0x02  # clean session
    payload = encode_string(client_id)
    if username is not None:
        flags |= 0x80
        payload += encode_string(username)
        if password is not None:
            flags |= 0x40
            payload += encode_string(password)
    header = encode_string("MQTT") + bytes([4, flags]) + keep_alive.to_bytes(2, "big")
    return packet(CONNECT, 0, header + payload)


def subscribe_packet(packet_id: int, topic: str, qos: int) -> bytes:
    return packet(SUBSCRIBE, 0x02, packet_id.to_bytes(2, "big") + encode_string(topic) + bytes([qos]))


def publish_packet(topic: str, payload: bytes, qos: int = 0, packet_id: int = 0, retain: bool = False) -> bytes:
    body = encode_string(topic) + (packet_id.to_bytes(2, "big") if qos else b"") + payload
    return packet(PUBLISH, (qos << 1) | (1 if retain else 0), body)


def puback_packet(packet_id: int) -> bytes:
    return packet(PUBACK, 0, packet_id.to_bytes(2, "big"))


def parse_publish(flags: int, body: bytes) -> tuple[str, int, int, bytes]:
    """Returns (topic, qos, packet id or 0, payload)."""
    if len(body) < 2:
        raise MqttError("malformed PUBLISH")
    n = int.from_bytes(body[:2], "big")
    topic = body[2:2 + n].decode("utf-8", errors="replace")
    pos = 2 + n
    qos = (flags >> 1) & 0x03
    packet_id = 0
    if qos:
        packet_id = int.from_bytes(body[pos:pos + 2], "big")
        pos += 2
    return topic, qos, packet_id, body[pos:]


def read_packet(sock: socket.socket, remaining=None) -> tuple[int, int, bytes]:
    """Reads one packet: (type, flags, body). Raises ConnectionError when the peer closes.
    `remaining` returns the seconds left: asked before every read, since a socket timeout
    alone starts again with every byte."""
    def read_exact(n: int) -> bytes:
        data = bytearray()
        while n:
            if remaining:
                sock.settimeout(remaining())
            chunk = sock.recv(min(n, 65536))
            if not chunk:
                raise ConnectionError("connection closed")
            n -= len(chunk)
            data += chunk[:MAX_INCOMING_BYTES - len(data)]
        return bytes(data)

    first = read_exact(1)[0]
    length, shift = 0, 0
    for _ in range(4):
        byte = read_exact(1)[0]
        length |= (byte & 0x7F) << shift
        if not byte & 0x80:
            break
        shift += 7
    else:
        raise MqttError("malformed remaining length")
    return first >> 4, first & 0x0F, read_exact(length)


# --- request / ack ------------------------------------------------------------------

def send_command(settings: MqttSettings, device_id: str, command: str, params: dict | None = None,
                 request_id: str | None = None) -> dict:
    """Publishes one command and returns the device's ack ({"id", "command", "ok", "message", "data"})."""
    request_id = request_id or f"api-{uuid.uuid4().hex[:12]}"
    message = json.dumps({"id": request_id, "command": command, "params": params or {},
                          "deviceId": device_id}).encode()
    topic_out = command_topic(settings, device_id)
    topic_ack = topic_out + "/ack"
    deadline = time.monotonic() + settings.timeout_sec

    def remaining() -> float:
        left = deadline - time.monotonic()
        if left <= 0:
            raise socket.timeout()
        return left

    try:
        sock = socket.create_connection((settings.host, settings.port), timeout=settings.timeout_sec)
    except OSError as e:
        raise MqttError(f"cannot connect to {settings.host}:{settings.port}: {e}") from e
    if settings.tls_ca:
        try:
            sock = ssl.create_default_context(cafile=settings.tls_ca).wrap_socket(sock, server_hostname=settings.host)
        except OSError as e:
            sock.close()
            raise MqttError(f"TLS with {settings.host}:{settings.port} failed: {e}") from e

    with sock:
        acked_by_broker = False
        try:
            sock.sendall(connect_packet(f"status-server-{uuid.uuid4().hex[:8]}", 30,
                                        settings.username, settings.password))
            kind, _, body = read_packet(sock, remaining)
            if kind != CONNACK or len(body) < 2:
                raise MqttError("broker did not answer CONNECT")
            if body[1] != 0:
                raise MqttError(f"broker refused the connection (CONNACK code {body[1]})")

            sock.sendall(subscribe_packet(1, topic_ack, 1))
            sock.sendall(publish_packet(topic_out, message, qos=1, packet_id=2))
            while True:
                kind, flags, body = read_packet(sock, remaining)
                if kind == SUBACK and body[2:3] == b"\x80":
                    raise MqttError("broker refused the ack subscription")
                if kind == PUBACK and body[:2] == (2).to_bytes(2, "big"):
                    acked_by_broker = True
                elif kind == PUBLISH:
                    topic, qos, packet_id, payload = parse_publish(flags, body)
                    if qos:
                        sock.sendall(puback_packet(packet_id))
                    if topic != topic_ack:
                        continue
                    try:
                        ack = json.loads(payload)
                    except (ValueError, RecursionError):
                        continue  # not ours or garbled; keep waiting for the matching one
                    if isinstance(ack, dict) and ack.get("id") == request_id:
                        try:
                            sock.sendall(packet(DISCONNECT, 0, b""))
                        except OSError:
                            pass
                        return ack
        except socket.timeout:
            if acked_by_broker:
                raise AckTimeout(f"no ack from device '{device_id}' within {settings.timeout_sec:g} s") from None
            raise MqttError("broker did not acknowledge the command in time") from None
        except (ConnectionError, OSError) as e:
            raise MqttError(f"connection to the broker failed: {e}") from e
