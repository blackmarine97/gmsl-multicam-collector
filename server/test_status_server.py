"""Contract tests for status_server.py:  python3 -m unittest server/test_status_server.py"""
import json
import os
import re
import shutil
import socket
import ssl
import subprocess
import tempfile
import threading
import time
import unittest
import unittest.mock
import urllib.error
import urllib.request
from pathlib import Path

import mqtt_control
import status_server
from mqtt_control import MqttSettings

SAMPLE = json.loads((Path(__file__).parent.parent / "samples" / "status_report.json").read_text())
# Section 3.4 of the assignment, as printed there.
ASSIGNMENT_EXAMPLE = {
    "channel_status": [{"id": 0, "fps": 28, "queue_length": 5}],
    "sync_status": {"max_offset_ms": 1.8, "locked": True},
    "sensor_status": {"temperature": 24.5, "humidity": 60.2, "acceleration": 0.03},
}


def start_server(**kwargs):
    server = status_server.make_server("127.0.0.1", 0, None, quiet=True, **kwargs)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, f"http://127.0.0.1:{server.server_address[1]}"


def http(base, method, path, body=None, headers=None):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(base + path, data=data, method=method,
                                 headers={"Content-Type": "application/json", **(headers or {})})
    try:
        with urllib.request.urlopen(req, timeout=10) as r:
            return r.status, json.loads(r.read() or b"null")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"null")


class FakeBroker:
    """Just enough of an MQTT broker for the control path, with the device built in:
    a command published on video/control (or gmsl/<id>/cmd) is answered on <topic>/ack the way the
    collector answers it (unless `online` is False, which models a disconnected device)."""

    KNOWN = {"start", "stop", "set_fps", "ping"}

    def __init__(self):
        self.online = True
        self.commands = []  # (topic, payload dict) as received
        self._subs = []     # (socket, topic)
        self._lock = threading.Lock()
        self._listener = socket.socket()
        self._listener.bind(("127.0.0.1", 0))
        self._listener.listen()
        self.port = self._listener.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()

    def close(self):
        self._listener.close()

    def _accept(self):
        while True:
            try:
                conn, _ = self._listener.accept()
            except OSError:
                return
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    def _serve(self, conn):
        with conn:
            try:
                while True:
                    kind, flags, body = mqtt_control.read_packet(conn)
                    if kind == mqtt_control.CONNECT:
                        conn.sendall(mqtt_control.packet(mqtt_control.CONNACK, 0, b"\x00\x00"))
                    elif kind == mqtt_control.SUBSCRIBE:
                        n = int.from_bytes(body[2:4], "big")
                        with self._lock:
                            self._subs.append((conn, body[4:4 + n].decode()))
                        conn.sendall(mqtt_control.packet(mqtt_control.SUBACK, 0, body[:2] + bytes([body[4 + n]])))
                    elif kind == mqtt_control.PUBLISH:
                        topic, qos, packet_id, payload = mqtt_control.parse_publish(flags, body)
                        if qos:
                            conn.sendall(mqtt_control.puback_packet(packet_id))
                        self._on_publish(topic, json.loads(payload))
                    elif kind == mqtt_control.DISCONNECT:
                        return
            except (ConnectionError, OSError):
                return
            finally:
                with self._lock:
                    self._subs = [(c, t) for c, t in self._subs if c is not conn]

    def _on_publish(self, topic, message):
        with self._lock:
            self.commands.append((topic, message))
            subs = [c for c, t in self._subs if t == topic + "/ack"]
        if not self.online or not (topic == "video/control" or topic.endswith("/cmd")):
            return
        ok = message["command"] in self.KNOWN
        ack = {"id": message["id"], "command": message["command"], "ok": ok,
               "message": "done" if ok else f"unknown command '{message['command']}'", "data": {}}
        # A stray ack for another request first: the server must wait for its own id.
        stray = {**ack, "id": "someone-else"}
        for c in subs:
            for a in (stray, ack):
                c.sendall(mqtt_control.publish_packet(topic + "/ack", json.dumps(a).encode()))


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
        cls.server.server_close()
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

    def test_post_status_takes_the_device_from_the_body(self):
        report = dict(SAMPLE, deviceId="cam-body")
        code, body = self.request("POST", "/status", report)
        self.assertEqual((code, body["accepted"]), (201, True))
        self.assertEqual(self.request("GET", "/status?deviceId=cam-body"), (200, report))
        self.assertEqual(self.request("POST", "/status", raw=b"{nope")[0], 400)
        self.assertEqual(self.request("POST", "/status", {"deviceId": "x"})[0], 400)

    def test_rejects_wrong_types_in_optional_and_required_sections(self):
        for change in ({"channel_status": {}}, {"sync_status": []}, {"sensor_status": None}, {"state": "dancing"},
                       {"video": {}}, {"sync": {}}, {"sensors": {}}):
            self.assertEqual(self.request("POST", "/status", {**ASSIGNMENT_EXAMPLE, **change})[0], 400, change)

    def test_device_in_the_path_names_a_report_without_one(self):
        self.assertEqual(self.request("POST", "/api/v1/devices/by-path/status", ASSIGNMENT_EXAMPLE)[0], 201)
        self.assertEqual(self.request("GET", "/status?deviceId=by-path"),
                         (200, {**ASSIGNMENT_EXAMPLE, "deviceId": "by-path"}))

    def test_device_id_cannot_leave_the_data_directory(self):
        before = sorted(Path(self.tmp.name).parent.glob("*.jsonl"))
        for bad in ("../escaped", "a/b", "", "x\n", "x" * 65, 7, None):
            code, _ = self.request("POST", "/status", dict(SAMPLE, deviceId=bad))
            self.assertEqual(code, 400, repr(bad))
        self.assertEqual(sorted(Path(self.tmp.name).parent.glob("*.jsonl")), before)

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
        cls.server.server_close()

    def post(self, headers, path="/status"):
        req = urllib.request.Request(self.base + path, data=json.dumps(SAMPLE).encode(),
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
        device_path = f"/api/v1/devices/{SAMPLE['deviceId']}/status"
        self.assertEqual(self.post({}, device_path), 401)
        self.assertEqual(self.post({"Authorization": "Bearer s3cret"}, device_path), 201)

    def test_reads_stay_open(self):
        with urllib.request.urlopen(self.base + "/health", timeout=5) as r:
            self.assertEqual(r.status, 200)

    def test_control_needs_the_token(self):
        # Checked before anything else, so no broker is needed to see the 401.
        self.assertEqual(http(self.base, "POST", "/control", {"command": "stop"})[0], 401)


def report(base, device):
    return http(base, "POST", f"/api/v1/devices/{device}/status", dict(SAMPLE, deviceId=device))


class LatestStatusTest(unittest.TestCase):
    """GET /status: the latest status of the collector, as the assignment names it."""

    def setUp(self):
        self.server, self.base = start_server()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()

    def test_no_device_yet(self):
        self.assertEqual(http(self.base, "GET", "/status")[0], 404)

    def test_single_device_needs_no_id(self):
        report(self.base, "cam-a")
        code, status = http(self.base, "GET", "/status")
        self.assertEqual(code, 200)
        self.assertEqual(status["deviceId"], "cam-a")
        for key in ("video", "sync", "sensors", "storage"):
            self.assertIn(key, status)
        self.assertIn("files", status["storage"], "saved file list")

    def test_the_assignments_example_is_accepted_as_printed(self):
        self.assertEqual(http(self.base, "POST", "/status", ASSIGNMENT_EXAMPLE)[0], 201)
        code, latest = http(self.base, "GET", "/status")
        self.assertEqual(code, 200)
        self.assertEqual({k: latest[k] for k in ASSIGNMENT_EXAMPLE}, ASSIGNMENT_EXAMPLE)
        # A collector that gives its name is still found without naming it.
        self.assertEqual(http(self.base, "POST", "/status", SAMPLE)[0], 201)
        self.assertEqual(http(self.base, "GET", "/status"), (200, SAMPLE))

    def test_several_devices_need_an_id(self):
        report(self.base, "cam-a")
        report(self.base, "cam-b")
        self.assertEqual(http(self.base, "GET", "/status")[0], 400)
        code, status = http(self.base, "GET", "/status?deviceId=cam-b")
        self.assertEqual((code, status["deviceId"]), (200, "cam-b"))
        self.assertEqual(http(self.base, "GET", "/status?deviceId=ghost")[0], 404)
        self.assertEqual(http(self.base, "GET", "/status?deviceId=a/b")[0], 400)


class ControlTest(unittest.TestCase):
    """POST /control forwarded over MQTT and answered with the device's ack."""

    def setUp(self):
        self.broker = FakeBroker()
        self.server, self.base = start_server(mqtt=MqttSettings("127.0.0.1", self.broker.port, timeout_sec=1.0))
        report(self.base, "cam-a")

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.broker.close()

    def test_start_and_stop_reach_the_device(self):
        code, body = http(self.base, "POST", "/control", {"command": "stop"})
        self.assertEqual(code, 200, body)
        self.assertEqual(body["command"], "stop")
        self.assertTrue(body["ack"]["ok"])
        self.assertEqual(http(self.base, "POST", "/control", {"command": "start"})[0], 200)

        topics = [t for t, _ in self.broker.commands]
        self.assertEqual(topics, ["video/control", "video/control"], "the control topic of the assignment")
        sent = self.broker.commands[0][1]
        self.assertEqual((sent["command"], sent["deviceId"]), ("stop", "cam-a"))
        self.assertTrue(sent["id"], "a request id so the ack can be matched")
        self.assertEqual(body["ack"]["id"], sent["id"], "the stray ack for another id was skipped")

    def test_other_commands_and_params_pass_through(self):
        code, body = http(self.base, "POST", "/control", {"command": "set_fps", "params": {"fps": 25}, "deviceId": "cam-a"})
        self.assertEqual(code, 200, body)
        self.assertEqual(self.broker.commands[-1][1]["params"], {"fps": 25})

    def test_device_scoped_route(self):
        self.assertEqual(http(self.base, "POST", "/api/v1/devices/cam-z/control", {"command": "ping"})[0], 200)
        self.assertEqual(self.broker.commands[-1][1]["deviceId"], "cam-z")
        self.assertEqual(http(self.base, "POST", "/api/v1/devices/cam-z/control",
                              {"command": "ping", "deviceId": "cam-a"})[0], 409)

    def test_control_topic_can_be_per_device(self):
        settings = MqttSettings("127.0.0.1", self.broker.port, timeout_sec=1.0, control_topic="gmsl/{deviceId}/cmd")
        self.assertTrue(mqtt_control.send_command(settings, "cam-a", "ping")["ok"])
        self.assertEqual(self.broker.commands[-1][0], "gmsl/cam-a/cmd")

    def test_rejected_command_is_422(self):
        code, body = http(self.base, "POST", "/control", {"command": "self_destruct"})
        self.assertEqual(code, 422)
        self.assertIn("unknown command", body["error"])
        self.assertFalse(body["ack"]["ok"])

    def test_disconnected_device_times_out(self):
        self.broker.online = False
        code, body = http(self.base, "POST", "/control", {"command": "stop"})
        self.assertEqual(code, 504)
        self.assertIn("no ack", body["error"])

    def test_waiting_commands_are_limited(self):
        with unittest.mock.patch.object(status_server, "MAX_CONTROLS", 2):
            server, base = start_server(mqtt=MqttSettings("127.0.0.1", self.broker.port, timeout_sec=1.0))
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        report(base, "cam-a")
        self.broker.online = False
        codes = []
        threads = [threading.Thread(target=lambda: codes.append(http(base, "POST", "/control", {"command": "stop"})[0]))
                   for _ in range(6)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        self.assertEqual(sorted(codes), [503] * 4 + [504] * 2)
        self.broker.online = True
        self.assertEqual(http(base, "POST", "/control", {"command": "stop"})[0], 200, "their places are free again")

    def test_invalid_requests(self):
        self.assertEqual(http(self.base, "POST", "/control", {"params": {}})[0], 400)
        self.assertEqual(http(self.base, "POST", "/control", {"command": "stop", "params": [1]})[0], 400)
        self.assertEqual(http(self.base, "POST", "/control", {"command": "stop", "deviceId": "a b"})[0], 400)
        self.assertEqual(self.broker.commands, [], "nothing invalid reaches the broker")

    def test_ambiguous_device(self):
        report(self.base, "cam-b")
        self.assertEqual(http(self.base, "POST", "/control", {"command": "stop"})[0], 400)


class RestoreTest(unittest.TestCase):
    """What a restarted server still knows from its data directory."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.addCleanup(self.tmp.cleanup)

    def write(self, device, received, tail=""):
        line = json.dumps({"receivedAt": received, "status": {**ASSIGNMENT_EXAMPLE, "deviceId": device}})
        (self.dir / f"{device}.jsonl").write_text(line + "\n" + tail)

    def test_reports_survive_a_restart(self):
        first = status_server.StatusStore(self.dir)
        for n in range(3):
            first.add("cam-a", {**ASSIGNMENT_EXAMPLE, "deviceId": "cam-a", "state": "recording", "n": n})
        again = status_server.StatusStore(self.dir)
        self.assertEqual(again.latest("cam-a")["n"], 2)
        self.assertEqual([s["n"] for s in again.history("cam-a", 10)], [0, 1, 2])
        self.assertEqual(again.devices(), first.devices())

    def test_devices_silent_for_long_are_not_restored(self):
        self.write("old-rig", "2020-01-01T00:00:00.000Z")
        self.write("new-rig", status_server.utc_now())
        self.assertEqual([d["deviceId"] for d in status_server.StatusStore(self.dir).devices()], ["new-rig"])

    def test_a_cut_off_last_line_costs_only_itself(self):
        self.write("cam-a", status_server.utc_now(), tail='{"receivedAt": "2026-')
        (self.dir / "junk.jsonl").write_bytes(b"\xff\xfe not json\n[]\n7\n")
        store = status_server.StatusStore(self.dir)
        self.assertEqual([d["deviceId"] for d in store.devices()], ["cam-a"])
        store.add("cam-a", {**ASSIGNMENT_EXAMPLE, "deviceId": "cam-a", "n": 9})
        self.assertEqual(status_server.StatusStore(self.dir).latest("cam-a")["n"], 9)

    def test_only_the_end_of_a_large_file_is_read(self):
        store = status_server.StatusStore(self.dir)
        for n in range(50):
            store.add("cam-a", {**ASSIGNMENT_EXAMPLE, "deviceId": "cam-a", "n": n})
        with unittest.mock.patch.object(status_server, "RESTORE_MAX_BYTES", 1000):
            history = status_server.StatusStore(self.dir).history("cam-a", 100)
        self.assertEqual(history[-1]["n"], 49)
        self.assertLess(len(history), 10)


class StorageFailureTest(unittest.TestCase):
    def test_a_report_that_cannot_be_stored_is_answered_with_500(self):
        with tempfile.TemporaryDirectory() as tmp:
            server = status_server.make_server("127.0.0.1", 0, Path(tmp), quiet=True)
            self.addCleanup(server.server_close)
            self.addCleanup(server.shutdown)
            threading.Thread(target=server.serve_forever, daemon=True).start()
            base = f"http://127.0.0.1:{server.server_address[1]}"
            (Path(tmp) / "cam.jsonl").mkdir()  # in the way: opening the file fails
            code, body = http(base, "POST", "/status", {**SAMPLE, "deviceId": "cam"})
            self.assertEqual(code, 500)
            self.assertIn("cannot store", body["error"])
            self.assertEqual(http(base, "GET", "/status")[0], 200, "still the latest one in memory")
            (Path(tmp) / "cam.jsonl").rmdir()
            self.assertEqual(http(base, "POST", "/status", {**SAMPLE, "deviceId": "cam"})[0], 201)

    @unittest.skipUnless(os.path.exists("/dev/full"), "needs Linux")
    def test_a_full_disk_leaves_no_half_line(self):
        import resource
        import signal
        with tempfile.TemporaryDirectory() as tmp:
            store = status_server.StatusStore(Path(tmp))
            store.add("cam", {**SAMPLE, "n": 1})
            size = (Path(tmp) / "cam.jsonl").stat().st_size
            limits, handler = resource.getrlimit(resource.RLIMIT_FSIZE), signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            try:
                resource.setrlimit(resource.RLIMIT_FSIZE, (size + 10, limits[1]))
                with self.assertRaises(OSError):
                    store.add("cam", {**SAMPLE, "n": 2})
            finally:
                resource.setrlimit(resource.RLIMIT_FSIZE, limits)
                signal.signal(signal.SIGXFSZ, handler)
            store.add("cam", {**SAMPLE, "n": 3})
            self.assertEqual([r["n"] for r in status_server.StatusStore(Path(tmp)).history("cam", 9)], [1, 3])


class LimitsTest(unittest.TestCase):
    """A misbehaving client may cost itself its connection, not the others the server."""

    def serve(self, **kwargs):
        server, base = start_server(**kwargs)
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        return server, base

    def connect(self, server):
        s = socket.create_connection(server.server_address, timeout=5)
        self.addCleanup(s.close)
        return s

    def limit(self, **values):
        for name, value in values.items():
            patch = unittest.mock.patch.object(status_server, name, value)
            patch.start()
            self.addCleanup(patch.stop)

    def test_silent_connection_is_closed(self):
        self.limit(REQUEST_TIMEOUT_SEC=0.3)
        server, base = self.serve()
        idle = self.connect(server)
        half = self.connect(server)
        half.sendall(b"POST /status HTTP/1.1\r\nHost: x\r\nContent-Length: 500\r\n\r\n{")
        self.assertEqual(idle.recv(100), b"", "closed by the server")
        self.assertEqual(half.recv(100), b"", "also in the middle of a request")
        self.assertEqual(http(base, "GET", "/health")[0], 200)

    def test_sending_a_byte_now_and_then_buys_no_time(self):
        self.limit(REQUEST_TIMEOUT_SEC=1)
        server, _ = self.serve()
        slow = self.connect(server)
        slow.settimeout(0.1)
        started = time.monotonic()
        slow.sendall(b"GET /health HTTP/1.1\r\nX: ")
        while time.monotonic() - started < 5:
            try:
                slow.sendall(b"a")
                self.assertEqual(slow.recv(100), b"")
                break
            except TimeoutError:
                continue
            except ConnectionError:
                break
        self.assertLess(time.monotonic() - started, 4)

    def test_idle_connections_cannot_keep_others_out(self):
        self.limit(MAX_CONNECTIONS=2)
        server, base = self.serve()
        held = [self.connect(server) for _ in range(2)]
        for s in held:  # answered, so both are being served; they stay open (keep-alive)
            s.sendall(b"GET /health HTTP/1.1\r\nHost: x\r\n\r\n")
            self.assertIn(b"200", s.recv(1000))
            time.sleep(0.05)
        self.assertEqual(http(base, "GET", "/health")[0], 200, "a new client is served")
        held[0].settimeout(5)
        self.assertEqual(self.drain(held[0]), b"", "in the place of the one silent for longest")
        for _ in range(20):
            self.assertEqual(http(base, "GET", "/health")[0], 200)

    @staticmethod
    def drain(s):
        while s.recv(1000):
            pass
        return b""

    def test_clients_that_do_not_read_their_answer_make_room(self):
        self.limit(MAX_CONNECTIONS=3, SLOW_REPLY_SEC=0.2)
        server, base = self.serve()
        for _ in range(40):
            http(base, "POST", "/status", {**SAMPLE, "deviceId": "cam", "pad": "x" * 200_000})
        for _ in range(3):
            s = socket.socket()
            self.addCleanup(s.close)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
            s.connect(server.server_address)
            s.sendall(b"GET /api/v1/devices/cam/status/history?limit=1000 HTTP/1.1\r\nHost: x\r\n\r\n")
        time.sleep(0.5)
        self.assertEqual(http(base, "GET", "/health")[0], 200)

    @unittest.skipUnless(shutil.which("openssl"), "needs openssl")
    def test_stalled_tls_handshake_does_not_block_others(self):
        with tempfile.TemporaryDirectory() as tmp:
            cert, key = f"{tmp}/c.pem", f"{tmp}/k.pem"
            subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", key, "-out", cert,
                            "-days", "1", "-subj", "/CN=localhost"], check=True, capture_output=True)
            server, _ = self.serve(tls_cert=cert, tls_key=key)
        self.connect(server)  # connects and never says a word
        context = ssl.create_default_context()
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
        url = f"https://127.0.0.1:{server.server_address[1]}/health"
        with urllib.request.urlopen(url, timeout=5, context=context) as r:
            self.assertEqual(r.status, 200)

    def test_new_devices_are_refused_when_full(self):
        self.limit(MAX_DEVICES=2)
        _, base = self.serve()
        for name in ("a", "b"):
            self.assertEqual(http(base, "POST", "/status", {**SAMPLE, "deviceId": name})[0], 201)
        self.assertEqual(http(base, "POST", "/status", {**SAMPLE, "deviceId": "c"})[0], 503)
        self.assertEqual(http(base, "POST", "/status", {**SAMPLE, "deviceId": "a"})[0], 201, "known ones go on")

    def test_a_long_silent_device_makes_room_for_a_new_one(self):
        self.limit(MAX_DEVICES=2)
        with tempfile.TemporaryDirectory() as tmp:
            for n, name in enumerate(("oldest.jsonl", "oldest.jsonl.1", "old.jsonl")):
                (Path(tmp) / name).write_text("")
                os.utime(Path(tmp) / name, (1000 + n, 1000 + n))
            store = status_server.StatusStore(Path(tmp))
            store.add("new", SAMPLE)
            self.assertEqual(sorted(f.name for f in Path(tmp).iterdir()), ["new.jsonl", "old.jsonl"],
                             "files left from before the start count too")
            store.add("newer", SAMPLE)
            with self.assertRaises(status_server.TooManyDevices):
                store.add("newest", SAMPLE)
            self.assertEqual([d["deviceId"] for d in store.devices()], ["new", "newer"])

    def test_history_in_memory_is_limited(self):
        size = len(json.dumps(SAMPLE))
        self.limit(MAX_HISTORY_BYTES=10 * size)
        store = status_server.StatusStore(None)
        store.add("quiet", SAMPLE)
        for n in range(40):
            store.add("busy", {**SAMPLE, "n": n})
        self.assertEqual(len(store.history("quiet", 100)), 1, "the busy one pays")
        kept = [r["n"] for r in store.history("busy", 100)]
        self.assertEqual(kept, list(range(40 - len(kept), 40)))
        self.assertLessEqual(len(kept), 9)
        self.assertGreater(len(kept), 5)

    def test_report_files_do_not_grow_for_ever(self):
        with tempfile.TemporaryDirectory() as tmp:
            size = len(json.dumps(SAMPLE))
            with unittest.mock.patch.object(status_server, "MAX_FILE_BYTES", 5 * size):
                store = status_server.StatusStore(Path(tmp))
                for n in range(40):
                    store.add("cam", {**SAMPLE, "uptimeSec": n})
                    used = sum(f.stat().st_size for f in Path(tmp).iterdir())
                    self.assertLess(used, 13 * size)
            self.assertEqual(sorted(f.name for f in Path(tmp).iterdir()), ["cam.jsonl", "cam.jsonl.1"])
            self.assertEqual(status_server.StatusStore(Path(tmp)).latest("cam")["uptimeSec"], 39, "restart finds the newest")


class WebPageTest(unittest.TestCase):
    """Any page open in a browser on this machine can send requests to localhost."""

    PAGE = "http://localhost:8081"

    def setUp(self):
        self.broker = FakeBroker()
        self.addCleanup(self.broker.close)
        self.server, self.base = start_server(mqtt=MqttSettings("127.0.0.1", self.broker.port, timeout_sec=1),
                                              allow_origins=frozenset({self.PAGE}))
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        http(self.base, "POST", "/status", SAMPLE)

    def test_a_foreign_page_cannot_stop_the_recording(self):
        for origin in ("http://evil.example", "null", self.base):
            code, _ = http(self.base, "POST", "/control", {"command": "stop"},
                           {"Origin": origin, "Content-Type": "text/plain"})
            self.assertEqual(code, 403, origin)
            self.assertEqual(http(self.base, "POST", "/status", SAMPLE, {"Origin": origin})[0], 403)
        self.assertEqual(self.broker.commands, [])

    def test_the_allowed_page_can(self):
        request = urllib.request.Request(self.base + "/control", method="OPTIONS", headers={"Origin": self.PAGE})
        with urllib.request.urlopen(request, timeout=5) as r:
            self.assertEqual((r.status, r.headers["Access-Control-Allow-Origin"]), (204, self.PAGE))
            self.assertIn("Content-Type", r.headers["Access-Control-Allow-Headers"])
        self.assertEqual(http(self.base, "POST", "/control", {"command": "stop"}, {"Origin": self.PAGE})[0], 200)
        request = urllib.request.Request(self.base + "/status", headers={"Origin": self.PAGE})
        with urllib.request.urlopen(request, timeout=5) as r:
            self.assertEqual(r.headers["Access-Control-Allow-Origin"], self.PAGE)

    def test_other_pages_get_no_permission(self):
        request = urllib.request.Request(self.base + "/control", method="OPTIONS", headers={"Origin": "http://evil.example"})
        with self.assertRaises(urllib.error.HTTPError) as e:
            urllib.request.urlopen(request, timeout=5)
        self.assertEqual(e.exception.code, 403)
        self.assertIsNone(e.exception.headers["Access-Control-Allow-Origin"])


class HostileJsonTest(unittest.TestCase):
    def test_every_bad_body_gets_an_answer(self):
        server, base = start_server()
        self.addCleanup(server.server_close)
        self.addCleanup(server.shutdown)
        sample = json.dumps(SAMPLE)[:-1]
        for body in ("[" * 100_000, '{"a":' + "9" * 5000 + "}", sample + ',"x":NaN}', sample + ',"x":1e999}', "\ud800x"):
            request = urllib.request.Request(base + "/status", data=body.encode("utf-8", "surrogatepass"), method="POST")
            with self.assertRaises(urllib.error.HTTPError, msg=body[:20]) as e:
                urllib.request.urlopen(request, timeout=5)
            self.assertEqual(e.exception.code, 400, body[:20])


class MqttReadingTest(unittest.TestCase):
    def serve_ack(self, before):
        """A broker that sends `before(topic)` ahead of the ack."""
        broker = FakeBroker()
        self.addCleanup(broker.close)
        original = broker._on_publish

        def on_publish(topic, message):
            for conn, _ in list(broker._subs):
                before(conn, topic)
            original(topic, message)
        broker._on_publish = on_publish
        return MqttSettings("127.0.0.1", broker.port, timeout_sec=1)

    def test_a_huge_message_is_not_kept(self):
        a, b = socket.socketpair()
        self.addCleanup(a.close)
        self.addCleanup(b.close)
        threading.Thread(target=lambda: a.sendall(mqtt_control.publish_packet("t", b"x" * 5_000_000) + b"\xd0\x00"),
                         daemon=True).start()
        _, _, body = mqtt_control.read_packet(b)
        self.assertEqual(len(body), mqtt_control.MAX_INCOMING_BYTES)
        self.assertEqual(mqtt_control.read_packet(b)[0], mqtt_control.PINGRESP, "the rest was skipped")

    def test_the_ack_after_a_huge_message_is_found(self):
        settings = self.serve_ack(lambda c, t: c.sendall(mqtt_control.publish_packet(t + "/ack", b"[" * 3_000_000)))
        self.assertTrue(mqtt_control.send_command(settings, "d", "ping")["ok"])

    def test_a_trickling_broker_cannot_stretch_the_time_limit(self):
        def trickle(conn, topic):
            conn.sendall(b"\x30\x7f")
            for _ in range(30):
                conn.sendall(b"x")
                time.sleep(0.1)
        started = time.monotonic()
        with self.assertRaises((mqtt_control.AckTimeout, mqtt_control.MqttError)):
            mqtt_control.send_command(self.serve_ack(trickle), "d", "ping")
        self.assertLess(time.monotonic() - started, 2)


class ControlWithoutBrokerTest(unittest.TestCase):
    def test_disabled_without_mqtt(self):
        server, base = start_server()
        try:
            self.assertEqual(http(base, "POST", "/control", {"command": "stop", "deviceId": "x"})[0], 503)
        finally:
            server.shutdown()
            server.server_close()

    def test_unreachable_broker_is_502(self):
        with socket.socket() as s:  # a port nobody listens on
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        server, base = start_server(mqtt=MqttSettings("127.0.0.1", port, timeout_sec=1.0))
        try:
            code, body = http(base, "POST", "/control", {"command": "stop", "deviceId": "x"})
            self.assertEqual(code, 502)
            self.assertIn("MQTT broker", body["error"])
        finally:
            server.shutdown()
            server.server_close()


class MqttEncodingTest(unittest.TestCase):
    """Byte-exact checks against MQTT 3.1.1 examples."""

    def test_remaining_length(self):
        for n, encoded in ((0, b"\x00"), (127, b"\x7f"), (128, b"\x80\x01"), (16383, b"\xff\x7f"),
                           (16384, b"\x80\x80\x01"), (268435455, b"\xff\xff\xff\x7f")):
            self.assertEqual(mqtt_control.encode_remaining_length(n), encoded, n)

    def test_connect_with_credentials(self):
        p = mqtt_control.connect_packet("c", 30, "u", "p")
        self.assertEqual(p[:2], b"\x10\x13")
        self.assertEqual(p[2:12], b"\x00\x04MQTT\x04\xc2\x00\x1e", "protocol, level 4, user+pass+clean, keep-alive")

    def test_qos1_publish_round_trip(self):
        p = mqtt_control.publish_packet("a/b", b"hi", qos=1, packet_id=7)
        self.assertEqual(p[0], 0x32)
        self.assertEqual(mqtt_control.parse_publish(p[0] & 0x0F, p[2:]), ("a/b", 1, 7, b"hi"))


if __name__ == "__main__":
    unittest.main()
