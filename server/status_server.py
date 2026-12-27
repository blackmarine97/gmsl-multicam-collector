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
import ssl
import sys
import threading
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
MAX_BODY_BYTES = 1 << 20
# After a restart only devices that reported this recently come back. Restoring every device ever
# seen would make POST /control without a deviceId ambiguous.
RESTORE_MAX_AGE_SEC = 3600
RESTORE_MAX_BYTES = 4 << 20  # read from the end of each file
# A device's file is renamed to .jsonl.1 at this size, replacing the one before, so a device
# takes at most twice this. The device count is limited as well: each name gets its own file.
MAX_FILE_BYTES = 16 << 20
MAX_DEVICES = 100
# Longer than the 20-30 s between the reports a collector sends over one connection.
REQUEST_TIMEOUT_SEC = 60
MAX_CONNECTIONS = 100
SPEC_PATH = Path(__file__).with_name("openapi.yaml")


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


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
    def __init__(self, data_dir: Path | None, history: int = 1000) -> None:
        self._lock = threading.Lock()
        self._history: dict[str, deque] = {}
        self._meta: dict[str, dict] = {}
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
                    entries.append((entry, received.timestamp()))
            except (ValueError, KeyError, TypeError, AttributeError):
                continue  # blank, cut off or not ours
        if not entries or datetime.now(timezone.utc).timestamp() - entries[-1][1] > RESTORE_MAX_AGE_SEC:
            return
        last = entries[-1][0]
        self._history[path.stem] = deque((e["status"] for e, _ in entries), maxlen=self._max)
        self._meta[path.stem] = {"deviceId": path.stem, "reports": len(entries), "lastSeen": last["receivedAt"]}
        if "state" in last["status"]:
            self._meta[path.stem]["state"] = last["status"]["state"]

    def add(self, device_id: str, status: dict) -> str:
        received = utc_now()
        with self._lock:
            if device_id not in self._meta and len(self._meta) >= MAX_DEVICES:
                raise TooManyDevices(f"already keeping reports of {MAX_DEVICES} devices")
            self._history.setdefault(device_id, deque(maxlen=self._max)).append(status)
            meta = self._meta.setdefault(device_id, {"deviceId": device_id, "reports": 0})
            meta["lastSeen"] = received
            if "state" in status:
                meta["state"] = status["state"]
            meta["reports"] += 1
            if self._data_dir:
                path = self._data_dir / f"{device_id}.jsonl"
                with open(path, "a", encoding="utf-8") as f:
                    f.write(json.dumps({"receivedAt": received, "status": status}) + "\n")
                    full = f.tell() >= MAX_FILE_BYTES
                if full:
                    # The report just written starts the new file, so a restart finds it.
                    os.replace(path, path.with_name(path.name + ".1"))
                    with open(path, "w", encoding="utf-8") as f:
                        f.write(json.dumps({"receivedAt": received, "status": status}) + "\n")
        return received

    def latest(self, device_id: str) -> dict | None:
        with self._lock:
            h = self._history.get(device_id)
            return h[-1] if h else None

    def history(self, device_id: str, limit: int) -> list | None:
        with self._lock:
            h = self._history.get(device_id)
            return list(h)[-limit:] if h is not None else None

    def devices(self) -> list:
        with self._lock:
            return sorted(self._meta.values(), key=lambda m: m["deviceId"])


def make_handler(store: StatusStore, quiet: bool, auth_token: str | None, mqtt: MqttSettings | None):
    class Handler(BaseHTTPRequestHandler):
        server_version = "gmsl-status/1.0"
        protocol_version = "HTTP/1.1"  # keep-alive, matches the C++ client
        timeout = REQUEST_TIMEOUT_SEC  # a silent client must not hold its thread for ever

        def log_message(self, fmt, *args):  # noqa: N802 (stdlib name)
            if not quiet:
                super().log_message(fmt, *args)

        def _send(self, code: int, payload, content_type: str = "application/json") -> None:
            body = payload if isinstance(payload, bytes) else json.dumps(payload).encode()
            self.send_response(code)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            if self.close_connection:
                self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)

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

        def do_GET(self):  # noqa: N802
            url = urlparse(self.path)
            if url.path == "/health":
                return self._send(200, {"status": "ok"})
            if url.path == "/status":
                requested = parse_qs(url.query).get("deviceId", [None])[0]
                if requested is not None and not DEVICE_ID_RE.match(requested):
                    return self._error(400, "invalid deviceId")
                device = self._resolve_device(requested)
                if device is None:
                    return None
                latest = store.latest(device)
                return self._send(200, latest) if latest else self._error(404, "device has not reported")
            if url.path == "/openapi.yaml":
                return self._send(200, SPEC_PATH.read_bytes(), "application/yaml")
            if url.path == "/api/v1/devices":
                return self._send(200, store.devices())
            if m := ROUTE_LATEST.match(url.path):
                latest = store.latest(m["id"])
                return self._send(200, latest) if latest else self._error(404, "device has not reported")
            if m := ROUTE_HISTORY.match(url.path):
                try:
                    limit = int(parse_qs(url.query).get("limit", ["50"])[0])
                except ValueError:
                    return self._error(400, "limit must be an integer")
                history = store.history(m["id"], max(1, min(limit, 1000)))
                return self._send(200, history) if history is not None else self._error(404, "device has not reported")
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
            try:
                return json.loads(self.rfile.read(length)), True
            except (json.JSONDecodeError, UnicodeDecodeError):
                self._error(400, "body is not valid JSON")
                return None, False

        def do_POST(self):  # noqa: N802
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
            try:
                ack = mqtt_control.send_command(mqtt, device, command, body.get("params"))
            except AckTimeout as e:
                return self._error(504, f"{e} (is it connected to the broker?)")
            except MqttError as e:
                return self._error(502, f"MQTT broker: {e}")
            result = {"deviceId": device, "command": command, "ack": ack}
            if ack.get("ok") is True:
                return self._send(200, result)
            return self._send(422, {"error": str(ack.get("message") or "the device rejected the command"), **result})

    return Handler


class StatusHTTPServer(ThreadingHTTPServer):
    """One thread per connection, but no more than MAX_CONNECTIONS of them."""

    def __init__(self, *args) -> None:
        self._slots = threading.BoundedSemaphore(MAX_CONNECTIONS)
        super().__init__(*args)

    def process_request(self, request, client_address) -> None:
        if not self._slots.acquire(blocking=False):
            self.shutdown_request(request)  # full: the client may try again
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self._slots.release()
            raise

    def process_request_thread(self, request, client_address) -> None:
        try:
            super().process_request_thread(request, client_address)
        finally:
            self._slots.release()

    def handle_error(self, request, client_address) -> None:
        error = sys.exc_info()[1]
        if isinstance(error, OSError):  # reset, timeout, failed TLS handshake: the client's doing
            print(f"connection from {client_address[0]}: {error}", flush=True)
        else:
            super().handle_error(request, client_address)


def make_server(host: str, port: int, data_dir: Path | None, quiet: bool = False, auth_token: str | None = None,
                tls_cert: str | None = None, tls_key: str | None = None,
                mqtt: MqttSettings | None = None) -> ThreadingHTTPServer:
    server = StatusHTTPServer((host, port), make_handler(StatusStore(data_dir), quiet, auth_token, mqtt))
    if tls_cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(tls_cert, tls_key)
        # The handshake happens on the first read, in the connection's own thread and within
        # its timeout. Done while accepting, one silent client would keep everyone else out.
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
    parser.add_argument("--mqtt-control-topic", default=os.environ.get("STATUS_MQTT_CONTROL_TOPIC", "video/control"),
                        help="topic POST /control publishes to; {deviceId} is replaced by the device")
    parser.add_argument("--control-timeout", type=float, default=float(os.environ.get("STATUS_CONTROL_TIMEOUT", "5")),
                        help="seconds to wait for the device's ack")
    args = parser.parse_args()
    mqtt = (MqttSettings(args.mqtt_host, args.mqtt_port, args.mqtt_username, args.mqtt_password, args.control_timeout,
                         args.mqtt_control_topic)
            if args.mqtt_host else None)
    server = make_server(args.host, args.port, Path(args.data_dir) if args.data_dir else None, args.quiet,
                         args.auth_token, args.tls_cert, args.tls_key, mqtt)
    scheme = "https" if args.tls_cert else "http"
    control = f"mqtt://{args.mqtt_host}:{args.mqtt_port}" if mqtt else "off"
    print(f"status server listening on {scheme}://{args.host}:{args.port} (data: {args.data_dir}, "
          f"auth: {'on' if args.auth_token else 'off'}, control: {control})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
