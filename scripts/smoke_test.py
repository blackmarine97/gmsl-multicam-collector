#!/usr/bin/env python3
"""End-to-end smoke test (standard library only).

Starts the real status server and the real collector binary as separate
processes, then checks from the outside that the whole system works:

  1. collector runs for N seconds and exits with code 0 (also on SIGINT)
  2. every channel produced segments; manifest, sync log, sensor CSVs exist
  3. scripts/verify_sync.py passes  (skew <= 2 ms, aligned segments, ...)
  4. scripts/inspect_h264.py passes (every segment SPS/PPS/IDR, frame counts)
  5. status server received DeviceStatus reports with the required fields
  6. run_summary.json agrees: 4 channels, ~target fps, no sync violations
  7. invalid configuration is rejected with exit code 2

Usage:
  scripts/smoke_test.py [--bin build/src/gmsl_collector] [--duration 8] [--resolution 1920x1080]
Exit code 0 = all checks passed.
"""
from __future__ import annotations

import argparse
import json
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
from pathlib import Path

from run_dir import resolve_run

ROOT = Path(__file__).resolve().parent.parent
REQUIRED_STATUS_FIELDS = ("deviceId", "timestamp", "uptimeSec", "state", "video", "sync", "sensors", "control")


class Checks:
    def __init__(self) -> None:
        self.results: list[tuple[str, bool, str]] = []

    def check(self, name: str, ok: bool, detail: str = "") -> bool:
        self.results.append((name, ok, detail))
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}{': ' + detail if detail else ''}", flush=True)
        return ok

    @property
    def passed(self) -> bool:
        return all(ok for _, ok, _ in self.results)


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def fragment_samples(data: bytes) -> list[int]:
    """Frames in each whole moof + mdat pair of an MP4 that was never closed."""
    counts, pos, pending = [], 0, None
    while pos + 8 <= len(data):
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        if size < 8 or pos + size > len(data):
            break
        if kind == b"moof":
            trun = data.index(b"trun", pos)
            pending = struct.unpack(">I", data[trun + 8:trun + 12])[0]
        elif kind == b"mdat" and pending is not None:
            counts.append(pending)
            pending = None
        pos += size
    return counts


def decoded_frames(path: Path) -> int | None:
    """Frames ffmpeg gets out of a file; None without ffmpeg."""
    if not shutil.which("ffmpeg"):
        return None
    p = subprocess.run(["ffmpeg", "-v", "error", "-i", str(path), "-f", "framecrc", "-"], capture_output=True, text=True, timeout=60)
    return sum(1 for line in p.stdout.splitlines() if line and not line.startswith("#"))


def http_json(url: str):
    with urllib.request.urlopen(url, timeout=3) as r:
        return json.loads(r.read())


def wait_for_server(base: str, timeout: float = 10.0) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            return http_json(base + "/health")["status"] == "ok"
        except OSError:
            time.sleep(0.1)
    return False


def run_script(name: str, out: Path) -> tuple[int, str]:
    p = subprocess.run([sys.executable, str(ROOT / "scripts" / name), str(out)], capture_output=True, text=True)
    return p.returncode, p.stdout


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bin", type=Path, default=ROOT / "build" / "src" / "gmsl_collector")
    ap.add_argument("--duration", type=float, default=8.0)
    ap.add_argument("--resolution", default="1920x1080")
    ap.add_argument("--channels", type=int, default=4)
    ap.add_argument("--fps", type=float, default=30.0)
    ap.add_argument("--keep", action="store_true", help="keep the output directory")
    args = ap.parse_args()

    if not args.bin.exists():
        print(f"collector binary not found: {args.bin} (build first)", file=sys.stderr)
        return 2

    checks = Checks()
    work = Path(tempfile.mkdtemp(prefix="gmsl_smoke_"))
    out = work / "output"
    port = free_port()
    base = f"http://127.0.0.1:{port}"
    device = "smoke-01"
    print(f"Smoke test: {args.channels}ch {args.resolution} @{args.fps}fps for {args.duration}s  (work dir {work})")

    server = subprocess.Popen([sys.executable, str(ROOT / "server" / "status_server.py"), "--host", "127.0.0.1",
                               "--port", str(port), "--data-dir", str(work / "status-data"), "--quiet"])
    try:
        print("\n[1] processes")
        if not checks.check("status server is up", wait_for_server(base)):
            return 1

        shipped = subprocess.run([str(args.bin), "--config", str(ROOT / "config" / "default.json"), "--print-config"],
                                 capture_output=True, text=True, timeout=10)
        checks.check("config/default.json is valid", shipped.returncode == 0, shipped.stderr.strip()[:120])
        # The real interval is 20-30 s; a short run needs faster reports to see periodic ones.
        run_cfg = work / "smoke.json"
        run_cfg.write_text(json.dumps({"status": {"intervalSec": 2, "allowShortInterval": True}}))
        cmd = [str(args.bin), "--config", str(run_cfg), "--output", str(out),
               "--device-id", device, "--channels", str(args.channels), "--resolution", args.resolution,
               "--fps", str(args.fps), "--segment", str(max(1.0, args.duration / 3)), "--duration", str(args.duration),
               "--status-url", base, "--no-mqtt", "--log-level", "warn"]
        t0 = time.monotonic()
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=args.duration + 60)
        elapsed = time.monotonic() - t0
        checks.check("collector exit code 0", p.returncode == 0, f"code {p.returncode}, {elapsed:.1f}s")
        errors = [line for line in p.stderr.splitlines() if "[ERROR]" in line]
        checks.check("no ERROR log lines", not errors, errors[0] if errors else "")

        print("\n[2] output files")
        out = resolve_run(out)
        for name in ("sync/sync_log_seg000000.csv", "segments.csv", "run_summary.json", "config_used.json"):
            checks.check(f"{name} exists", (out / name).exists())
        for ch in range(args.channels):
            segs = sorted((out / f"ch{ch}").glob("*.h264"))
            parts = list((out / f"ch{ch}").glob("*.part"))
            checks.check(f"ch{ch} segments", len(segs) >= 2 and not parts, f"{len(segs)} files, {len(parts)} .part left")
        for sensor in ("temp0", "humidity0", "imu0"):
            checks.check(f"sensor {sensor} csv", any((out / "sensors").glob(f"{sensor}_seg*.csv")))

        print("\n[3] verify_sync.py")
        code, text = run_script("verify_sync.py", out)
        for line in text.splitlines():
            if "skew (complete sets)" in line:
                print("     " + line.strip())
        checks.check("verify_sync.py PASS", code == 0, text.strip().splitlines()[-1] if text.strip() else "")

        print("\n[4] inspect_h264.py")
        code, text = run_script("inspect_h264.py", out)
        checks.check("inspect_h264.py PASS", code == 0, text.strip().splitlines()[-1] if text.strip() else "")

        print("\n[5] status server")
        devices = http_json(base + "/api/v1/devices")
        entry = next((d for d in devices if d["deviceId"] == device), None)
        checks.check("device registered", entry is not None, json.dumps(entry))
        history = http_json(f"{base}/api/v1/devices/{device}/status/history?limit=100")
        checks.check("periodic + final reports received", len(history) >= 2, f"{len(history)} reports")
        missing = [f for f in REQUIRED_STATUS_FIELDS if f not in history[-1]] if history else ["<no reports>"]
        checks.check("DeviceStatus required fields", not missing, f"missing {missing}" if missing else "")
        checks.check("final report state is idle", bool(history) and history[-1]["state"] == "idle")

        print("\n[6] run_summary.json")
        summary = json.loads((out / "run_summary.json").read_text())
        chans = summary["video"]["channels"]
        checks.check("channel count", len(chans) == args.channels, str(len(chans)))
        delivered = [c["framesDelivered"] for c in chans]
        expected = args.fps * args.duration
        checks.check("frames per channel ~ fps x duration", all(abs(d - expected) <= 0.05 * expected for d in delivered),
                     f"{delivered} vs ~{expected:.0f}")
        sync = summary["sync"]
        checks.check("no out-of-spec sets", sync["outOfSpecSets"] == 0, f"max {sync['maxSkewUs']} us")
        checks.check("no capture queue drops", sync["inputDropped"] == 0)

        print("\n[7] error handling")
        bad = subprocess.run([str(args.bin), "--fps", "90"], capture_output=True, text=True, timeout=10)
        checks.check("invalid fps rejected (exit 2)", bad.returncode == 2, bad.stderr.splitlines()[0] if bad.stderr else "")
        sig_out = work / "sigint"
        proc = subprocess.Popen([str(args.bin), "--output", str(sig_out), "--resolution", "640x360", "--no-mqtt",
                                 "--no-status", "--log-level", "warn"], stderr=subprocess.PIPE, text=True)
        time.sleep(2.0)
        proc.send_signal(signal.SIGINT)
        code = proc.wait(timeout=15)
        checks.check("SIGINT -> graceful exit 0 with summary", code == 0 and (resolve_run(sig_out) / "run_summary.json").exists(),
                     f"code {code}")

        print("\n[8] MP4 container")
        mp4 = work / "mp4"
        p = subprocess.run([str(args.bin), "--output", str(mp4), "--resolution", "640x360", "--container", "mp4",
                            "--segment", "1", "--duration", "2.5", "--no-mqtt", "--no-status", "--log-level", "warn"],
                           capture_output=True, text=True, timeout=60)
        checks.check("mp4 run exit 0", p.returncode == 0, p.stderr[-120:])
        code, text = run_script("inspect_h264.py", mp4)
        checks.check("mp4 segments are well formed", code == 0, text.strip().splitlines()[-1] if text.strip() else "")
        code, text = run_script("verify_sync.py", mp4)
        checks.check("mp4 run passes sync verification", code == 0)

        killed = work / "killed"
        proc = subprocess.Popen([str(args.bin), "--output", str(killed), "--resolution", "640x360", "--container", "mp4",
                                 "--segment", "60", "--duration", "60", "--no-mqtt", "--no-status", "--log-level", "warn"])
        try:
            parts, deadline = [], time.monotonic() + 30
            while time.monotonic() < deadline and proc.poll() is None:
                parts = sorted(killed.glob("run_*/ch*/*.mp4.part"))
                if len(parts) == 4 and all(len(fragment_samples(p.read_bytes())) >= 3 for p in parts):
                    break
                time.sleep(0.1)
        finally:
            proc.kill()  # SIGKILL: no chance to close anything
            proc.wait(timeout=10)
        saved = [sum(fragment_samples(p.read_bytes())) for p in parts]
        checks.check("killed mp4 run keeps the frames recorded so far", len(saved) == 4 and min(saved) >= 60, f"frames {saved}")
        rows = {f.name.split("_seg")[0]: f.read_text().count("\n") - 1 for f in killed.glob("run_*/s*/*.csv")}
        checks.check("killed run keeps its sensor and sync log rows",
                     len(rows) == 4 and min(rows.values()) >= 1 and rows.get("sync_log", 0) >= 60, f"rows {rows}")
        decoded = [decoded_frames(p) for p in parts]
        checks.check("ffmpeg plays the unfinished mp4 files", None in decoded or decoded == saved and len(saved) == 4,
                     "skipped: no ffmpeg" if None in decoded else f"frames {decoded}")

        # What else may be in the output directory: another program's file, and the lost+found of a disk.
        foreign, locked = killed / "downloads" / "movie.mkv.part", killed / "lost+found"
        foreign.parent.mkdir()
        foreign.write_text("partial")
        locked.mkdir(mode=0)
        p = subprocess.run([str(args.bin), "--output", str(killed), "--resolution", "640x360", "--duration", "1", "--no-mqtt",
                            "--no-status", "--log-level", "warn"], capture_output=True, text=True, timeout=60)
        checks.check("restarting keeps the unfinished files", p.returncode == 0 and len(parts) == 4 and all(f.exists() for f in parts))

        checks.check("starting leaves other programs' files alone", p.returncode == 0 and foreign.exists(), p.stderr[-120:])
        locked.chmod(0o700)

        print("\n[9] storage limit")
        limited = work / "limited"
        limit_cfg = work / "limit.json"
        # One encoder thread: x264's auto thread count follows the core count and changes the output
        # size (8 s was 1.1 MB on 12 cores but 0.7 MB on a 4-core CI runner, so nothing was deleted).
        # With one thread the size is the same everywhere: about 65 KB/s, so 20 s is ~1.3 MB.
        limit_cfg.write_text(json.dumps({"storage": {"maxTotalMB": 1}, "video": {"encoderThreads": 1},
                                         "status": {"enabled": False}, "mqtt": {"enabled": False}}))
        p = subprocess.run([str(args.bin), "--config", str(limit_cfg), "--output", str(limited), "--resolution", "1280x720",
                            "--segment", "1", "--duration", "20", "--log-level", "warn"], capture_output=True, text=True, timeout=90)
        video_bytes = sum(f.stat().st_size for f in resolve_run(limited).glob("ch*/*.h264"))
        checks.check("video stays near the 1 MB limit", p.returncode == 0 and video_bytes <= 1_300_000, f"{video_bytes} bytes")
        checks.check("old segments were deleted", (resolve_run(limited) / "deleted_segments.csv").exists())
        code, text = run_script("verify_sync.py", limited)
        checks.check("verification understands deleted segments", code == 0)
        code, text = run_script("inspect_h264.py", limited)
        checks.check("remaining segments are intact", code == 0, text.strip().splitlines()[-1] if text.strip() else "")

        print("\n[10] restart")
        first = resolve_run(mp4)
        before = {p: p.read_bytes() for p in first.rglob("*") if p.is_file()}
        quick = [str(args.bin), "--output", str(mp4), "--resolution", "640x360", "--no-mqtt", "--no-status", "--log-level", "warn"]
        p = subprocess.run([*quick, "--duration", "2"], capture_output=True, text=True, timeout=60)
        checks.check("second run exits 0", p.returncode == 0, p.stderr[-120:])
        checks.check("first recording is untouched", all(p.exists() and p.read_bytes() == b for p, b in before.items()))
        checks.check("second run has its own directory", resolve_run(mp4) != first, resolve_run(mp4).name)
        proc = subprocess.Popen([*quick, "--duration", "4"], stderr=subprocess.PIPE, text=True)
        time.sleep(1.5)
        p = subprocess.run([*quick, "--duration", "1"], capture_output=True, text=True, timeout=60)
        checks.check("second collector on a busy directory is refused", p.returncode == 1 and "in use" in p.stderr)
        checks.check("the running collector is unaffected", proc.wait(timeout=20) == 0)
    finally:
        server.terminate()
        server.wait(timeout=5)

    total = len(checks.results)
    failed = sum(not ok for _, ok, _ in checks.results)
    print(f"\nSMOKE TEST: {'PASS' if checks.passed else 'FAIL'} ({total - failed}/{total} checks)")
    if args.keep or not checks.passed:
        print(f"output kept in {work}")
    else:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if checks.passed else 1


if __name__ == "__main__":
    sys.exit(main())
