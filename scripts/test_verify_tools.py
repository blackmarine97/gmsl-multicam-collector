#!/usr/bin/env python3
"""Tests for the analysis tools' PASS/FAIL verdicts on small synthetic runs.

Run from this directory:  python3 -m unittest -v test_verify_tools
"""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent


def run(script: str, *args: str) -> tuple[int, str]:
    proc = subprocess.run([sys.executable, str(HERE / script), *map(str, args)], capture_output=True, text=True)
    return proc.returncode, proc.stdout + proc.stderr


def write_run(root: Path, fps: float, sets: int = 12, with_segments: bool = True,
              config_fps: tuple[float, float] | None = None, gaps_ms: list[float] | None = None) -> None:
    """A two-channel run: a sync log, optionally segments with their frame files."""
    period = int(1e9 / fps)
    gaps = [int(g * 1e6) for g in gaps_ms] if gaps_ms else [period]  # repeated as needed
    stamps = [(i, 1_000_000_000 + sum(gaps[k % len(gaps)] for k in range(i))) for i in range(sets)]
    lines = ["set_id,reference_ts_ns,complete,skew_us,ch0_ts_ns,ch1_ts_ns"]
    lines += [f"{sid},{ts},1,100.000,{ts},{ts + 100_000}" for sid, ts in stamps]
    (root / "sync").mkdir()
    (root / "sync" / "sync_log_seg000000.csv").write_text("\n".join(lines) + "\n")

    manifest = ["channel,index,file,frames,bytes,first_capture_ts_ns,last_capture_ts_ns,first_set_id,last_set_id,"
                "starts_with_keyframe"]
    if with_segments:
        for ch in (0, 1):
            (root / f"ch{ch}").mkdir()
            frames = ["frame_index,set_id,sequence,capture_ts_ns,pts_us,keyframe,bytes"]
            frames += [f"{k},{sid},{k},{ts + ch * 100_000},0,{int(k == 0)},10" for k, (sid, ts) in enumerate(stamps)]
            (root / f"ch{ch}" / f"ch{ch}_seg000000.frames.csv").write_text("\n".join(frames) + "\n")
            (root / f"ch{ch}" / f"ch{ch}_seg000000.h264").write_bytes(b"")
            manifest.append(f"{ch},0,ch{ch}/ch{ch}_seg000000.h264,{sets},10,0,0,0,{sets - 1},1")
    (root / "segments.csv").write_text("\n".join(manifest) + "\n")
    if config_fps:
        (root / "config_used.json").write_text(json.dumps({"video": {"minFps": config_fps[0], "maxFps": config_fps[1]}}))


class VerifySync(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self) -> None:
        self.tmp.cleanup()

    def test_a_run_with_one_unsplit_log_still_passes(self) -> None:
        write_run(self.root, fps=30)
        (self.root / "sync" / "sync_log_seg000000.csv").rename(self.root / "sync_log.csv")
        self.assertEqual(run("verify_sync.py", self.root)[0], 0)

    def test_a_log_split_apart_from_the_video_fails(self) -> None:
        write_run(self.root, fps=30)
        (self.root / "sync" / "sync_log_seg000000.csv").rename(self.root / "sync" / "sync_log_seg000001.csv")
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 1, text)
        self.assertIn("[FAIL] frame files agree with sync log", text)

    def test_a_complete_run_passes(self) -> None:
        write_run(self.root, fps=30)
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 0, text)

    def test_a_sync_log_without_any_video_fails(self) -> None:
        """Regression: with no segments the file checks were skipped and the run passed."""
        write_run(self.root, fps=30, with_segments=False)
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 1, text)
        self.assertIn("[FAIL] video segments recorded", text)

    def test_frame_rate_window_comes_from_the_run_config(self) -> None:
        """Regression: 20..30 fps was hard-coded, so a valid 60 fps run failed."""
        write_run(self.root, fps=60, config_fps=(50, 60))
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 0, text)
        self.assertIn("frame rate in 50..60 fps", text)

        code, text = run("verify_sync.py", self.root, "--min-fps", "20", "--max-fps", "30")
        self.assertEqual(code, 1, text)

    def test_uneven_periods_are_judged_by_their_mean(self) -> None:
        """Regression: the median called a 30 fps stream with 32/32/32/32/40 ms periods 31.25 fps."""
        write_run(self.root, fps=30, sets=61, gaps_ms=[32, 32, 32, 32, 40])
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 0, text)

    def test_lost_frames_do_not_lower_the_rate(self) -> None:
        write_run(self.root, fps=30, sets=61, gaps_ms=[33.3] * 9 + [500])
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 0, text)

    def test_bursts_fail(self) -> None:
        """Three frames 10 ms apart every second (HLS stamped on arrival) is not 30 fps."""
        write_run(self.root, fps=30, sets=61, gaps_ms=[10, 10, 1000])
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 1, text)
        self.assertIn("[FAIL] per-channel frame rate", text)

    def test_a_fragment_row_in_segments_csv_is_skipped(self) -> None:
        write_run(self.root, fps=30)
        with open(self.root / "segments.csv", "a") as f:
            f.write("0,1,ch0/ch0_se\n")  # half a row from a failed write
        code, text = run("verify_sync.py", self.root)
        self.assertEqual(code, 0, text)


class InspectH264(unittest.TestCase):
    def test_nothing_to_inspect_fails(self) -> None:
        """Regression: an empty manifest printed '0/0 segments OK' and passed."""
        with tempfile.TemporaryDirectory() as tmp:
            write_run(Path(tmp), fps=30, with_segments=False)
            code, text = run("inspect_h264.py", tmp)
            self.assertEqual(code, 1, text)
            self.assertIn("no segment to inspect", text)


class AlignSensors(unittest.TestCase):
    def test_a_limit_for_a_sensor_without_data_fails(self) -> None:
        """Regression: limits were only checked for sensors found on disk."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            write_run(root, fps=30)
            (root / "sensors").mkdir()
            rows = ["timestamp_ns,value"] + [f"{1_000_000_000 + i * 33_333_333},20.0" for i in range(12)]
            (root / "sensors" / "temp0_seg000000.csv").write_text("\n".join(rows) + "\n")

            code, text = run("align_sensors.py", root, "--max-dt-ms", "temp0=100")
            self.assertEqual(code, 0, text)
            code, text = run("align_sensors.py", root, "--max-dt-ms", "temp0=100,imu0=10")
            self.assertEqual(code, 1, text)
            self.assertIn("imu0: no data recorded FAIL", text)


if __name__ == "__main__":
    unittest.main()
