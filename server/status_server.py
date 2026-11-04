#!/usr/bin/env python3
"""Status server implementing server/openapi.yaml.

Standard library only (no pip install needed), so it runs identically on a
developer machine, in CI and in the python:3.12-slim Docker image.

Storage: in-memory ring buffer per device + append-only JSONL file
(STATUS_DATA_DIR/<deviceId>.jsonl) so reports survive a restart for analysis.
"""
from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import ssl
import threading
from collections import deque
from datetime import datetime, timezone
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

DEVICE_ID = r"[A-Za-z0-9._-]{1,64}"
ROUTE_STATUS = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status$")
ROUTE_LATEST = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status/latest$")
ROUTE_HISTORY = re.compile(rf"^/api/v1/devices/(?P<id>{DEVICE_ID})/status/history$")

REQUIRED_FIELDS = ("deviceId", "timestamp", "uptimeSec", "state", "video", "sync", "sensors", "control")
MAX_BODY_BYTES = 1 << 20
SPEC_PATH = Path(__file__).with_name("openapi.yaml")


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def validate_status(body: object) -> str | None:
    """Return an error message, or None when the body satisfies DeviceStatus' required fields."""
    if not isinstance(body, dict):
        return "body must be a JSON object"
    missing = [f for f in REQUIRED_FIELDS if f not in body]
    if missing:
        return f"missing required fields: {', '.join(missing)}"
    if body["state"] not in ("recording", "idle"):
        return "state must be 'recording' or 'idle'"
    if not isinstance(body["video"], dict) or not isinstance(body["video"].get("channels"), list):
        return "video.channels must be an array"
    if not isinstance(body["sync"], dict) or "maxSkewUs" not in body["sync"]:
        return "sync.maxSkewUs is required"
    if not isinstance(body["sensors"], list):
        return "sensors must be an array"
    return None


class StatusStore:
    def __init__(self, data_dir: Path | None, history: int = 1000) -> None:
        self._lock = threading.Lock()
        self._history: dict[str, deque] = {}
        self._meta: dict[str, dict] = {}
        self._max = history
        self._data_dir = data_dir
        if data_dir:
            data_dir.mkdir(parents=True, exist_ok=True)

    def add(self, device_id: str, status: dict) -> str:
        received = utc_now()
        with self._lock:
            self._history.setdefault(device_id, deque(maxlen=self._max)).append(status)
            meta = self._meta.setdefault(device_id, {"deviceId": device_id, "reports": 0})
            meta.update(lastSeen=received, state=status.get("state"))
            meta["reports"] += 1
            if self._data_dir:
                with open(self._data_dir / f"{device_id}.jsonl", "a", encoding="utf-8") as f:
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


def make_handler(store: StatusStore, quiet: bool, auth_token: str | None):
    class Handler(BaseHTTPRequestHandler):
        server_version = "gmsl-status/1.0"
        protocol_version = "HTTP/1.1"  # keep-alive, matches the C++ client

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

        def do_GET(self):  # noqa: N802
            url = urlparse(self.path)
            if url.path == "/health":
                return self._send(200, {"status": "ok"})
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

        def do_POST(self):  # noqa: N802
            m = ROUTE_STATUS.match(urlparse(self.path).path)
            if not m:
                return self._reject_unread_body(404, "not found")
            # Reports change server state, so only they need the token; reads stay open.
            if auth_token:
                supplied = self.headers.get("Authorization", "")
                if not hmac.compare_digest(supplied.encode(), f"Bearer {auth_token}".encode()):
                    return self._reject_unread_body(401, "missing or invalid bearer token")
            try:
                length = int(self.headers.get("Content-Length") or 0)
            except ValueError:
                return self._reject_unread_body(400, "invalid Content-Length")
            if length <= 0 or length > MAX_BODY_BYTES:
                return self._reject_unread_body(400, "missing or oversized body")
            try:
                body = json.loads(self.rfile.read(length))
            except (json.JSONDecodeError, UnicodeDecodeError):
                return self._error(400, "body is not valid JSON")
            if error := validate_status(body):
                return self._error(400, error)
            if body["deviceId"] != m["id"]:
                return self._error(409, "deviceId in body does not match URL")
            received = store.add(m["id"], body)
            return self._send(HTTPStatus.CREATED, {"accepted": True, "receivedAt": received})

    return Handler


def make_server(host: str, port: int, data_dir: Path | None, quiet: bool = False, auth_token: str | None = None,
                tls_cert: str | None = None, tls_key: str | None = None) -> ThreadingHTTPServer:
    server = ThreadingHTTPServer((host, port), make_handler(StatusStore(data_dir), quiet, auth_token))
    if tls_cert:
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(tls_cert, tls_key)
        server.socket = context.wrap_socket(server.socket, server_side=True)
    return server


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default=os.environ.get("STATUS_HOST", "0.0.0.0"))
    parser.add_argument("--port", type=int, default=int(os.environ.get("STATUS_PORT", "8080")))
    parser.add_argument("--data-dir", default=os.environ.get("STATUS_DATA_DIR", "./status-data"))
    parser.add_argument("--quiet", action="store_true")
    parser.add_argument("--auth-token", default=os.environ.get("STATUS_AUTH_TOKEN"), help="require this bearer token on reports")
    parser.add_argument("--tls-cert", default=os.environ.get("STATUS_TLS_CERT"), help="serve HTTPS with this certificate")
    parser.add_argument("--tls-key", default=os.environ.get("STATUS_TLS_KEY"))
    args = parser.parse_args()
    server = make_server(args.host, args.port, Path(args.data_dir) if args.data_dir else None, args.quiet,
                         args.auth_token, args.tls_cert, args.tls_key)
    scheme = "https" if args.tls_cert else "http"
    print(f"status server listening on {scheme}://{args.host}:{args.port} (data: {args.data_dir}, "
          f"auth: {'on' if args.auth_token else 'off'})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
