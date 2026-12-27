#!/usr/bin/env python3
"""Status server implementing server/openapi.yaml.

Standard library only (no pip install needed), so it runs identically on a
developer machine, in CI and in the python:3.12-slim Docker image.

Storage: in-memory ring buffer per device + append-only JSONL file
(STATUS_DATA_DIR/<deviceId>.jsonl) so reports survive a restart. Devices heard from
in the last hour are known again as soon as the server is back.

Control: POST /control is forwarded to the device over MQTT (video/control)
and answered with the device's ack, when the server is given a broker (--mqtt-host).
"""
from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import socket
import ssl
import sys
import threading
import time
from collections import deque
from datetime import datetime, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

import mqtt_control
from mqtt_control import AckTimeout, MqttError, MqttSettings

DEVICE_ID = r"[A-Za-z0-9._-]{1,64}"
DEVICE_ID_RE = re.compile(rf"^{DEVICE_ID}$")
ROUTE_STATUS = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status$")
ROUTE_LATEST = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status/latest$")
ROUTE_HISTORY = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status/history$")
ROUTE_CONTROL = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/control$")

# The three sections of the assignment's status example. Everything else the collector
# sends is optional, but checked when present.
REQUIRED_SECTIONS = {"channel_status": list, "sync_status": dict, "sensor_status": dict}
# Reports without a deviceId (such as that example) are stored under this name.
UNNAMED_DEVICE = "unnamed"
MAX_BODY_BYTES = 256 << 10  # a report is about 7 KB
MAX_HISTORY_BYTES = 64 << 20  # reports in memory, all devices together
# After a restart only devices that reported this recently come back. Restoring every device ever
# seen would make POST /control without a deviceId ambiguous.
RESTORE_MAX_AGE_SEC = 3600
RESTORE_MAX_BYTES = 4 << 20  # read from the end of each file
# A device's file is renamed to .jsonl.1 at this size, replacing the one before, so a device
# takes at most twice this. The device count is limited as well: each name gets its own file.
# When all places are taken, a device silent for this long makes room for a new one.
MAX_FILE_BYTES = 16 << 20
MAX_DEVICES = 100
FORGET_DEVICE_AFTER_SEC = 3600
# For a whole request to arrive, counted from the end of the one before: longer than the
# 20-30 s between the reports a collector sends over one connection.
REQUEST_TIMEOUT_SEC = 60
MAX_CONNECTIONS = 100
MAX_CONTROLS = 20  # waiting for an ack at the same time; each holds a connection for seconds
SLOW_REPLY_SEC = 1  # when all connections are taken, one whose client reads this slowly makes room
SPEC_PATH = Path(__file__).with_name("openapi.yaml")


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def encode_json(value: object) -> bytes:
    """Raises ValueError for NaN and Infinity, which Python reads but JSON does not have."""
    return json.dumps(value, allow_nan=False).encode()


def validate_status(body: object) -> str | None:
    """Return an error message, or None when the body is a valid DeviceStatus."""
    if not isinstance(body, dict):
        return "body must be a JSON object"
    missing = [f for f in REQUIRED_SECTIONS if f not in body]
    if missing:
        return f"missing required fields: {', '.join(missing)}"
    for field, kind in REQUIRED_SECTIONS.items():
        if not isinstance(body[field], kind):
            return f"{field} must be an {'array' if kind is list else 'object'}"
    # It names the device's .jsonl file, so nothing that could leave the data directory.
    if "deviceId" in body and (not isinstance(body["deviceId"], str) or not DEVICE_ID_RE.fullmatch(body["deviceId"])):
        return "deviceId must be 1-64 characters of A-Z a-z 0-9 . _ -"
    if "state" in body and body["state"] not in ("recording", "idle"):
        return "state must be 'recording' or 'idle'"
    if "video" in body and (not isinstance(body["video"], dict) or not isinstance(body["video"].get("channels"), list)):
        return "video.channels must be an array"
    if "sync" in body and (not isinstance(body["sync"], dict) or "maxSkewUs" not in body["sync"]):
        return "sync.maxSkewUs is required"
    if "sensors" in body and not isinstance(body["sensors"], list):
        return "sensors must be an array"
    return None


def validate_control(body: object) -> str | None:
    """Return an error message, or None when the body is a valid ControlRequest."""
    if not isinstance(body, dict):
        return "body must be a JSON object"
    command = body.get("command")
    if not isinstance(command, str) or not command:
        return "missing string field 'command'"
    if "params" in body and not isinstance(body["params"], dict):
        return "'params' must be an object"
    device = body.get("deviceId")
    if device is not None and (not isinstance(device, str) or not DEVICE_ID_RE.fullmatch(device)):
        return "deviceId must be 1-64 characters of A-Z a-z 0-9 . _ -"
    return None


class TooManyDevices(Exception):
    pass


class StatusStore:
    """Reports are kept as JSON text: parsed, a report made for it takes ten times its size."""

    def __init__(self, data_dir: Path | None, history: int = 1000) -> None:
        self._lock = threading.Lock()
        self._history: dict[str, deque[bytes]] = {}
        self._sizes: dict[str, int] = {}  # bytes in each device's history
        self._meta: dict[str, dict] = {}
        self._last_seen: dict[str, float] = {}  # also of devices that only have a file
        self._max = history
        self._data_dir = data_dir
        if data_dir:
            data_dir.mkdir(parents=True, exist_ok=True)
            for path in sorted(data_dir.glob("*.jsonl")):
                try:
                    self._restore(path)
                except OSError as e:
                    print(f"cannot restore {path.name}: {e}", flush=True)

    def _restore(self, path: Path) -> None:
        """Loads the end of a device's file, unless the device has been silent for long."""
        if not DEVICE_ID_RE.fullmatch(path.stem):
            return
        self._last_seen[path.stem] = path.stat().st_mtime
        with open(path, "rb") as f:
            size = f.seek(0, os.SEEK_END)
            start = max(0, size - RESTORE_MAX_BYTES)
            f.seek(start)
            data = f.read()
        if data and not data.endswith(b"\n"):
            # The server died while writing: keep the next report off that broken line.
            with open(path, "ab") as f:
                f.write(b"\n")
        entries = deque(maxlen=self._max)
        for line in data.split(b"\n")[1 if start else 0:]:
            try:
                entry = json.loads(line)
                received = datetime.fromisoformat(entry["receivedAt"].replace("Z", "+00:00"))
                if validate_status(entry["status"]) is None:
                    entries.append((entry["receivedAt"], received.timestamp(), entry["status"].get("state"),
                                    encode_json(entry["status"])))
            except (ValueError, KeyError, TypeError, AttributeError, RecursionError):
                continue  # blank, cut off or not ours
        if not entries or time.time() - entries[-1][1] > RESTORE_MAX_AGE_SEC:
            return
        for *_, report in entries:
            self._remember(path.stem, report)
        last_received, _, state, _ = entries[-1]
        self._meta[path.stem] = {"deviceId": path.stem, "reports": len(entries), "lastSeen": last_received}
        if state is not None:
            self._meta[path.stem]["state"] = state

    def _remember(self, device_id: str, report: bytes) -> None:
        self._history.setdefault(device_id, deque()).append(report)
        self._sizes[device_id] = self._sizes.get(device_id, 0) + len(report)
        while len(self._history[device_id]) > self._max:
            self._drop_oldest(device_id)
        while sum(self._sizes.values()) > MAX_HISTORY_BYTES:
            # Whoever uses the most pays. The latest report of a device always stays.
            candidates = [d for d, h in self._history.items() if len(h) > 1]
            if not candidates:
                break
            self._drop_oldest(max(candidates, key=self._sizes.__getitem__))

    def _drop_oldest(self, device_id: str) -> None:
        self._sizes[device_id] -= len(self._history[device_id].popleft())

    def _make_room(self) -> None:
        """Forgets the devices silent for longest, and their files, until a new one fits."""
        while len(self._last_seen) >= MAX_DEVICES:
            oldest = min(self._last_seen, key=self._last_seen.__getitem__)
            if time.time() - self._last_seen[oldest] < FORGET_DEVICE_AFTER_SEC:
                raise TooManyDevices(f"already keeping reports of {MAX_DEVICES} devices")
            if self._data_dir:
                for name in (f"{oldest}.jsonl", f"{oldest}.jsonl.1"):
                    (self._data_dir / name).unlink(missing_ok=True)
            print(f"forgetting device {oldest}: silent for longest, and a new one needs the place", flush=True)
            for table in (self._last_seen, self._history, self._sizes, self._meta):
                table.pop(oldest, None)

    def add(self, device_id: str, status: dict) -> str:
        received = utc_now()
        report = encode_json(status)
        with self._lock:
            if device_id not in self._last_seen:
                self._make_room()
            self._last_seen[device_id] = time.time()
            self._remember(device_id, report)
            meta = self._meta.setdefault(device_id, {"deviceId": device_id, "reports": 0})
            meta["lastSeen"] = received
            if "state" in status:
                meta["state"] = status["state"]
            meta["reports"] += 1
            if self._data_dir:
                path = self._data_dir / f"{device_id}.jsonl"
                line = b'{"receivedAt": "%s", "status": %s}\n' % (received.encode(), report)
                size = path.stat().st_size if path.exists() else 0
                try:
                    with open(path, "ab") as f:
                        f.write(line)
                        full = f.tell() >= MAX_FILE_BYTES
                except OSError:
                    if path.exists() and path.stat().st_size > size:
                        os.truncate(path, size)  # half a line would spoil the next one as well
                    raise
                if full:
                    # The report just written starts the new file, so a restart finds it.
                    os.replace(path, path.with_name(path.name + ".1"))
                    path.write_bytes(line)
        return received

    def reports(self, device_id: str, limit: int) -> list[bytes] | None:
        """The newest `limit` reports as JSON text, oldest first; None for an unknown device."""
        with self._lock:
            h = self._history.get(device_id)
            return list(h)[-limit:] if h else None

    def latest(self, device_id: str) -> dict | None:
        reports = self.reports(device_id, 1)
        return json.loads(reports[-1]) if reports else None

    def history(self, device_id: str, limit: int) -> list | None:
        reports = self.reports(device_id, limit)
        return [json.loads(r) for r in reports] if reports is not None else None

    def devices(self) -> list:
        with self._lock:
            return sorted((dict(m) for m in self._meta.values()), key=lambda m: m["deviceId"])


def make_handler(store: StatusStore, quiet: bool, auth_token: str | None, mqtt: MqttSettings | None,
                 allow_origins: frozenset[str] = frozenset()):
    controls = threading.BoundedSemaphore(MAX_CONTROLS)

    class Handler(BaseHTTPRequestHandler):
        server_version = "gmsl-status/1.0"
        protocol_version = "HTTP/1.1"  # keep-alive, matches the C++ client

        def handle_one_request(self):
            self.server.expect_request(self.connection)
            super().handle_one_request()

        def log_message(self, fmt, *args):  # noqa: N802 (stdlib name)
            if not quiet:
                super().log_message(fmt, *args)

        def _send(self, code: int, payload, content_type: str = "application/json") -> None:
            body = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
            self._send_headers(code, content_type, len(body))
            self.wfile.write(body)

        def _send_headers(self, code: int, content_type: str, length: int) -> None:
            self.server.start_writing(self.connection)
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(length))
            if self.headers and self.headers.get("Origin") in allow_origins:
                self.send_header("Access-Control-Allow-Origin", self.headers["Origin"])
                self.send_header("Vary", "Origin")
            if self.close_connection:
                self.send_header("Connection", "close")
            self.end_headers()

        def _send_array(self, items: list[bytes]) -> None:
            """A JSON array of ready-made items, written one by one: together they can be large."""
            self._send_headers(200, "application/json", sum(map(len, items)) + 2 * max(len(items) - 1, 0) + 2)
            self.wfile.write(b"[")
            for n, item in enumerate(items):
                self.wfile.write((b", " if n else b"") + item)
            self.wfile.write(b"]")

        def _error(self, code: int, message: str) -> None:
            self._send(code, {"error": message})

        def _reject_unread_body(self, code: int, message: str) -> None:
            """Error reply when the request body was not consumed: on a keep-alive
            connection those bytes would be parsed as the next request."""
            self.close_connection = True
            self._error(code, message)

        def _resolve_device(self, requested: str | None) -> str | None:
            """The device a request is about: the one named, or the only one that has reported.
            Sends the error reply and returns None when that is ambiguous. Unnamed reports
            (a hand-made test, say) do not get in the way of a collector that gives its name."""
            if requested:
                return requested
            known = [d["deviceId"] for d in store.devices()]
            known = [d for d in known if d != UNNAMED_DEVICE] or known
            if len(known) == 1:
                return known[0]
            if not known:
                self._error(404, "no device has reported yet; name it with deviceId")
            else:
                self._error(400, f"several devices have reported ({', '.join(known)}); name one with deviceId")
            return None

        def _foreign_page(self) -> bool:
            """Whether a web page of another site sent this. Browsers let any page POST to
            localhost, so without this check one could stop a recording. They always name the
            page in Origin; programs such as the collector and curl send none."""
            origin = self.headers.get("Origin")
            return origin is not None and origin not in allow_origins

        def do_OPTIONS(self):  # noqa: N802
            """The browser asking whether a page may send a JSON request (Swagger UI does)."""
            self.server.start_reply(self.connection, REQUEST_TIMEOUT_SEC)
            if self.headers.get("Origin") is None or self._foreign_page():
                return self._reject_unread_body(403, "requests from this web page are not allowed")
            self.send_response(204)
            self.send_header("Access-Control-Allow-Origin", self.headers["Origin"])
            self.send_header("Access-Control-Allow-Methods", "GET, POST")
            self.send_header("Access-Control-Allow-Headers", "Content-Type, Authorization")
            self.send_header("Vary", "Origin")
            self.end_headers()

        def do_GET(self):  # noqa: N802
            self.server.start_reply(self.connection, REQUEST_TIMEOUT_SEC)
            url = urlparse(self.path)
            if url.path == "/health":
                return self._send(200, {"status": "ok"})
            if url.path == "/status":
                requested = parse_qs(url.query).get("deviceId", [None])[0]
                if requested is not None and not DEVICE_ID_RE.fullmatch(requested):
                    return self._error(400, "invalid deviceId")
                device = self._resolve_device(requested)
                if device is None:
                    return None
                latest = store.reports(device, 1)
                return self._send(200, latest[0]) if latest else self._error(404, "device has not reported")
            if url.path == "/openapi.yaml":
                return self._send(200, SPEC_PATH.read_bytes(), "application/yaml")
            if url.path == "/api/v1/devices":
                return self._send(200, store.devices())
            if m := ROUTE_LATEST.match(url.path):
                latest = store.reports(m["id"], 1)
                return self._send(200, latest[0]) if latest else self._error(404, "device has not reported")
            if m := ROUTE_HISTORY.match(url.path):
                try:
                    limit = int(parse_qs(url.query).get("limit", ["50"])[0])
                except ValueError:
                    return self._error(400, "limit must be an integer")
                history = store.reports(m["id"], max(1, min(limit, 1000)))
                return self._send_array(history) if history is not None else self._error(404, "device has not reported")
            return self._error(404, "not found")

        def _read_json_body(self):
            """Checks the token and reads the JSON body. Returns (body, True), or (None, False)
            after sending the error reply. Writes change state (store a report, steer a
            device), so only they need the token; reads stay open."""
            if auth_token:
                supplied = self.headers.get("Authorization", "")
                if not hmac.compare_digest(supplied.encode(), f"Bearer {auth_token}".encode()):
                    self._reject_unread_body(401, "missing or invalid bearer token")
                    return None, False
            try:
                length = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                self._reject_unread_body(400, "invalid Content-Length")
                return None, False
            if length <= 0 or length > MAX_BODY_BYTES:
                self._reject_unread_body(400, "missing or oversized body")
                return None, False
            data = self.rfile.read(length)
            self.server.start_reply(self.connection, REQUEST_TIMEOUT_SEC + (mqtt.timeout_sec if mqtt else 0))
            try:
                body = json.loads(data)
                encode_json(body)  # it will be passed on, so it has to be valid on the way out too
                return body, True
            except (ValueError, RecursionError):  # also NaN, numbers too long, nested too deep
                self._error(400, "body is not valid JSON")
                return None, False

        def do_POST(self):  # noqa: N802
            if self._foreign_page():
                return self._reject_unread_body(403, "requests from this web page are not allowed")
            path = urlparse(self.path).path
            if m := ROUTE_STATUS.match(path):
                return self._post_status(m["id"])
            if path == "/status":
                return self._post_status(None)
            if path == "/control":
                return self._post_control(None)
            if m := ROUTE_CONTROL.match(path):
                return self._post_control(m["id"])
            return self._reject_unread_body(404, "not found")

        def _post_status(self, path_device: str | None):
            """Stores a report. The device is the one in the path, else in the body, else unnamed."""
            body, ok = self._read_json_body()
            if not ok:
                return None
            if error := validate_status(body):
                return self._error(400, error)
            device_id = body.setdefault("deviceId", path_device or UNNAMED_DEVICE)
            if path_device and device_id != path_device:
                return self._error(409, "deviceId in body does not match URL")
            try:
                received = store.add(device_id, body)
            except TooManyDevices as e:
                return self._error(503, str(e))
            except OSError as e:  # disk full, no permission
                print(f"cannot store the report of {device_id}: {e}", flush=True)
                return self._error(500, f"cannot store the report: {e.strerror}")
            return self._send(HTTPStatus.CREATED, {"accepted": True, "receivedAt": received})

        def _post_control(self, path_device: str | None):
            body, ok = self._read_json_body()
            if not ok:
                return None
            if error := validate_control(body):
                return self._error(400, error)
            if path_device and body.get("deviceId") not in (None, path_device):
                return self._error(409, "deviceId in body does not match URL")
            if mqtt is None:
                return self._error(503, "control is disabled: the server was started without --mqtt-host")
            device = self._resolve_device(path_device or body.get("deviceId"))
            if device is None:
                return None
            command = body["command"]
            if not controls.acquire(blocking=False):
                return self._error(503, f"already waiting for the answers to {MAX_CONTROLS} commands")
            try:
                ack = mqtt_control.send_command(mqtt, device, command, body.get("params"))
            except AckTimeout as e:
                return self._error(504, f"{e} (is it connected to the broker?)")
            except MqttError as e:
                return self._error(502, f"MQTT broker: {e}")
            finally:
                controls.release()
            result = {"deviceId": device, "command": command, "ack": ack}
            if ack.get("ok") is True:
                return self._send(200, result)
            return self._send(422, {"error": str(ack.get("message") or "the device rejected the command"), **result})

    return Handler


class StatusHTTPServer(ThreadingHTTPServer):
    """One thread per connection, but no more than MAX_CONNECTIONS of them.

    Each connection has a deadline. A timeout on the socket would not do: it starts again
    with every byte, so a client sending one now and then would stay for ever."""

    def __init__(self, *args) -> None:
        self._slots = threading.BoundedSemaphore(MAX_CONNECTIONS)
        self._lock = threading.Lock()
        self._deadlines: dict[socket.socket, float] = {}
        self._waiting: set[socket.socket] = set()  # those whose request has not arrived yet
        self._writing: dict[socket.socket, float] = {}  # being answered, since when
        super().__init__(*args)

    def expect_request(self, connection: socket.socket) -> None:
        with self._lock:
            self._deadlines[connection] = time.monotonic() + REQUEST_TIMEOUT_SEC
            self._waiting.add(connection)
            self._writing.pop(connection, None)

    def start_reply(self, connection: socket.socket, seconds: float) -> None:
        with self._lock:
            self._deadlines[connection] = time.monotonic() + seconds
            self._waiting.discard(connection)

    def start_writing(self, connection: socket.socket) -> None:
        with self._lock:
            self._writing[connection] = time.monotonic()
            self._waiting.discard(connection)

    def _drop(self, connection: socket.socket) -> None:
        """Ends a connection served by another thread, which then sees it closed."""
        try:
            # Not SSLSocket's own shutdown(), which takes the TLS state away from that thread.
            socket.socket.shutdown(connection, socket.SHUT_RDWR)
        except OSError:
            pass  # already closed

    def service_actions(self) -> None:  # called at least every half second
        now = time.monotonic()
        with self._lock:
            for connection in [c for c, deadline in self._deadlines.items() if deadline < now]:
                self._drop(connection)

    def _slot_from_slowest(self) -> bool:
        """Takes the place of the client that has been silent for longest, else of the one
        that has been reading its answer for longest."""
        with self._lock:
            if self._waiting:
                connection = min(self._waiting, key=self._deadlines.__getitem__)
                self._waiting.discard(connection)
            elif self._writing:
                connection = min(self._writing, key=self._writing.__getitem__)
                if time.monotonic() - self._writing[connection] < SLOW_REPLY_SEC:
                    return False
                del self._writing[connection]
            else:
                return False
            self._drop(connection)
        return self._slots.acquire(timeout=1)

    def process_request(self, request, client_address) -> None:
        # Full: whoever has been silent for longest makes room. Turning the new one away
        # instead would let a few idle connections keep everyone else out.
        if not self._slots.acquire(blocking=False) and not self._slot_from_slowest():
            self.shutdown_request(request)
            return
        self.expect_request(request)
        try:
            super().process_request(request, client_address)
        except BaseException:
            self._release(request)
            raise

    def process_request_thread(self, request, client_address) -> None:
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._release(request)

    def _release(self, connection: socket.socket) -> None:
        with self._lock:
            self._deadlines.pop(connection, None)
            self._waiting.discard(connection)
            self._writing.pop(connection, None)
        self._slots.release()

    def handle_error(self, request, client_address) -> None:
        error = sys.exc_info()[1]
        if isinstance(error, OSError):  # reset, timeout, failed TLS handshake: the client's doing
            print(f"connection from {client_address[0]}: {error}", flush=True)
        else:
            super().handle_error(request, client_address)


def make_server(host: str, port: int, data_dir: Path | None, quiet: bool = False, auth_token: str | None = None,
                tls_cert: str | None = None, tls_key: str | None = None,
                mqtt: MqttSettings | None = None, allow_origins: frozenset[str] = frozenset()) -> ThreadingHTTPServer:
    server = StatusHTTPServer((host, port), make_handler(StatusStore(data_dir), quiet, auth_token, mqtt, allow_origins))
    if tls_cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(tls_cert, tls_key)
        # The handshake happens on the first read, in the connection's own thread and within
        # its time limit. Done while accepting, one silent client would keep everyone else out.
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
    return server


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default=os.environ.get("STATUS_HOST", "127.0.0.1"),
                        help="address to listen on; 0.0.0.0 opens it to the network (use --auth-token and TLS)")
    parser.add_argument("--port", type=int, default=int(os.environ.get("STATUS_PORT", "8080")))
    parser.add_argument("--data-dir", default=os.environ.get("STATUS_DATA_DIR", "./status-data"))
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--auth-token", default=os.environ.get("STATUS_AUTH_TOKEN"), help="require this bearer token on reports")
    parser.add_argument("--tls-cert", default=os.environ.get("STATUS_TLS_CERT"), help="serve HTTPS with this certificate")
    parser.add_argument("--tls-key", default=os.environ.get("STATUS_TLS_KEY"))
    parser.add_argument("--mqtt-host", default=os.environ.get("STATUS_MQTT_HOST"),
                        help="MQTT broker that POST /control forwards to (control is off without it)")
    parser.add_argument("--mqtt-port", type=int, default=int(os.environ.get("STATUS_MQTT_PORT", "1883")))
    parser.add_argument("--mqtt-username", default=os.environ.get("STATUS_MQTT_USERNAME"))
    parser.add_argument("--mqtt-password", default=os.environ.get("STATUS_MQTT_PASSWORD"))
    parser.add_argument("--mqtt-tls-ca", default=os.environ.get("STATUS_MQTT_TLS_CA"),
                        help="connect to the broker over TLS and trust the CA certificate in this file")
    parser.add_argument("--allow-origin", action="append", metavar="ORIGIN",
                        default=[o for o in os.environ.get("STATUS_ALLOW_ORIGIN", "").split(",") if o],
                        help="web page that may use this API from a browser, e.g. http://localhost:8081 (repeatable)")
    parser.add_argument("--mqtt-control-topic", default=os.environ.get("STATUS_MQTT_CONTROL_TOPIC", "video/control"),
                        help="topic POST /control publishes to; {deviceId} is replaced by the device")
    parser.add_argument("--control-timeout", type=float, default=float(os.environ.get("STATUS_CONTROL_TIMEOUT", "5")),
                        help="seconds to wait for the device's ack")
    args = parser.parse_args()
    mqtt = (MqttSettings(args.mqtt_host, args.mqtt_port, args.mqtt_username, args.mqtt_password, args.control_timeout,
                         args.mqtt_control_topic, args.mqtt_tls_ca)
            if args.mqtt_host else None)
    server = make_server(args.host, args.port, Path(args.data_dir) if args.data_dir else None, args.quiet,
                         args.auth_token, args.tls_cert, args.tls_key, mqtt, frozenset(args.allow_origin))
    scheme = "https" if args.tls_cert else "http"
    control = f"mqtt{'s' if args.mqtt_tls_ca else ''}://{args.mqtt_host}:{args.mqtt_port}" if mqtt else "off"
    print(f"status server listening on {scheme}://{args.host}:{args.port} (data: {args.data_dir}, "
          f"auth: {'on' if args.auth_token else 'off'}, control: {control})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
