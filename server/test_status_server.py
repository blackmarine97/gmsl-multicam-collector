"""Contract tests for status_server.py:  python3 -m unittest server/test_status_server.py"""
import json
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


if __name__ == "__main__":
    unittest.main()
