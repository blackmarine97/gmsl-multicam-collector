"""Contract tests for status_server.py:  python3 -m unittest server/test_status_server.py"""
import json
import re
import socket
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from pathlib import Path

import status_server

SAMPLE = json.loads((Path(__file__).parent.parent / "samples" / "status_report.json").read_text())


class StatusServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.server = status_server.make_server("127.0.0.1", 0, Path(cls.tmp.name), quiet=True)
        cls.base = f"http://127.0.0.1:{cls.server.server_address[1]}"
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.tmp.cleanup()

    def request(self, method, path, body=None, raw=None):
        data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
        req = urllib.request.Request(self.base + path, data=data, method=method,
                                     headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status, json.loads(r.read() or b"null")
        except urllib.error.HTTPError as e:
            return e.code, json.loads(e.read() or b"null")

    def test_health(self):
        self.assertEqual(self.request("GET", "/health"), (200, {"status": "ok"}))

    def test_post_then_latest_history_and_list(self):
        dev = SAMPLE["deviceId"]
        code, body = self.request("POST", f"/api/v1/devices/{dev}/status", SAMPLE)
        self.assertEqual(code, 201)
        self.assertTrue(body["accepted"])
        code, latest = self.request("GET", f"/api/v1/devices/{dev}/status/latest")
        self.assertEqual(code, 200)
        self.assertEqual(latest["sync"]["maxSkewUs"], SAMPLE["sync"]["maxSkewUs"])
        code, history = self.request("GET", f"/api/v1/devices/{dev}/status/history?limit=5")
        self.assertEqual(code, 200)
        self.assertGreaterEqual(len(history), 1)
        code, devices = self.request("GET", "/api/v1/devices")
        self.assertIn(dev, [d["deviceId"] for d in devices])
        self.assertTrue((Path(self.tmp.name) / f"{dev}.jsonl").exists())

    def test_rejects_invalid_bodies(self):
        self.assertEqual(self.request("POST", "/api/v1/devices/x/status", raw=b"{nope")[0], 400)
        self.assertEqual(self.request("POST", "/api/v1/devices/x/status", {"deviceId": "x"})[0], 400)
        bad_state = dict(SAMPLE, deviceId="x", state="dancing")
        self.assertEqual(self.request("POST", "/api/v1/devices/x/status", bad_state)[0], 400)

    def test_rejects_device_id_mismatch(self):
        self.assertEqual(self.request("POST", "/api/v1/devices/other/status", SAMPLE)[0], 409)

    def test_unknown_device_and_route(self):
        self.assertEqual(self.request("GET", "/api/v1/devices/ghost/status/latest")[0], 404)
        self.assertEqual(self.request("GET", "/nope")[0], 404)

    def raw_exchange(self, *requests):
        """Sends requests on ONE connection; returns each reply's status line (b"" once closed)."""
        with socket.create_connection(self.server.server_address[:2], timeout=3) as s:
            lines = []
            for request in requests:
                try:
                    s.sendall(request)
                    lines.append(self.read_response(s))
                except OSError:
                    lines.append(b"")
            return lines

    @staticmethod
    def read_response(s):
        """Reads one whole response (headers and body may arrive separately); returns its status line."""
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = s.recv(4096)
            if not chunk:
                return b""
            data += chunk
        head, _, body = data.partition(b"\r\n\r\n")
        match = re.search(rb"content-length: (\d+)", head, re.IGNORECASE)
        remaining = int(match[1]) - len(body) if match else 0
        while remaining > 0:
            chunk = s.recv(4096)
            if not chunk:
                break
            remaining -= len(chunk)
        return head.split(b"\r\n")[0]

    def test_invalid_content_length_gets_400_not_a_crash(self):
        first = self.raw_exchange(b"POST /api/v1/devices/x/status HTTP/1.1\r\nHost: x\r\nContent-Length: abc\r\n\r\n")[0]
        self.assertIn(b" 400 ", first)

    def test_unread_body_cannot_corrupt_the_next_request(self):
        get = b"GET /health HTTP/1.1\r\nHost: x\r\n\r\n"
        for head in (b"POST /nope HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\n\r\nabcd",
                     b"POST /api/v1/devices/x/status HTTP/1.1\r\nHost: x\r\nContent-Length: 2000000\r\n\r\nabcd"):
            lines = self.raw_exchange(head, get)
            self.assertNotIn(b"200", lines[0])
            self.assertEqual(lines[1], b"", "server must close instead of parsing the body as a request")


class AuthenticationTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = status_server.make_server("127.0.0.1", 0, None, quiet=True, auth_token="s3cret")
        cls.base = f"http://127.0.0.1:{cls.server.server_address[1]}"
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def post(self, headers):
        dev = SAMPLE["deviceId"]
        req = urllib.request.Request(f"{self.base}/api/v1/devices/{dev}/status", data=json.dumps(SAMPLE).encode(),
                                     method="POST", headers={"Content-Type": "application/json", **headers})
        try:
            with urllib.request.urlopen(req, timeout=5) as r:
                return r.status
        except urllib.error.HTTPError as e:
            return e.code

    def test_report_needs_the_right_token(self):
        self.assertEqual(self.post({}), 401)
        self.assertEqual(self.post({"Authorization": "Bearer wrong"}), 401)
        self.assertEqual(self.post({"Authorization": "Bearer s3cret"}), 201)

    def test_reads_stay_open(self):
        with urllib.request.urlopen(self.base + "/health", timeout=5) as r:
            self.assertEqual(r.status, 200)


if __name__ == "__main__":
    unittest.main()
