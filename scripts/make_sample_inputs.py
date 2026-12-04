#!/usr/bin/env python3
"""Creates the sample INPUT data in samples/input/ (the files are committed; this
script documents how they were made and can rebuild them).

  ch0.mp4 .. ch3.mp4      10 s, 640x360, 30 fps H.264 clips, one per channel
                          (needs ffmpeg with libx264)
  temperature.csv         time_s,value      1 Hz, 120 s, slow warm-up
  humidity.csv            time_s,value      1 Hz, 120 s
  acceleration.csv        time_s,x,y,z      100 Hz, 20 s, vibration plus two bumps

Every clip shows a running frame counter, so a mosaic of the recorded channels
(scripts/preview_mosaic.py) shows at a glance that the channels advance together.

Usage: scripts/make_sample_inputs.py [--ffmpeg ffmpeg] [--out samples/input] [--sensors-only]
"""
from __future__ import annotations

import argparse
import math
import random
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# One lavfi test source per channel so the channels look different.
SOURCES = [
    "testsrc2=size=640x360:rate=30",
    "smptehdbars=size=640x360:rate=30",
    "testsrc=size=640x360:rate=30",
    "rgbtestsrc=size=640x360:rate=30",
]


def make_videos(ffmpeg: str, out: Path) -> None:
    for ch, source in enumerate(SOURCES):
        # The counter is drawn as a moving bar (no font needed): its x position is the frame number.
        # overlay (not drawbox) because drawbox in ffmpeg 4.x cannot use the frame number n.
        graph = "color=c=white:s=16x40:r=30[bar];[0:v][bar]overlay=x='mod(n*8,640)':y=320:shortest=1"
        subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-f", "lavfi", "-i", source,
                        "-filter_complex", graph, "-t", "10", "-c:v", "libx264", "-preset", "veryslow", "-crf", "32",
                        "-pix_fmt", "yuv420p", "-g", "30", "-movflags", "+faststart", str(out / f"ch{ch}.mp4")],
                       check=True)


def write_csv(path: Path, header: str, rows: list[tuple[float, ...]]) -> None:
    with open(path, "w", newline="\n") as f:
        f.write(header + "\n")
        for row in rows:
            f.write(",".join(f"{v:.3f}" if i == 0 else f"{v:.4f}" for i, v in enumerate(row)) + "\n")


def make_sensors(out: Path) -> None:
    rng = random.Random(7)
    temperature = [(t, 22.0 + 3.0 * (1 - math.exp(-t / 40.0)) + rng.gauss(0, 0.05)) for t in range(120)]
    humidity = [(t, 48.0 - 4.0 * (1 - math.exp(-t / 60.0)) + rng.gauss(0, 0.3)) for t in range(120)]
    acceleration = []
    for i in range(2000):
        t = i / 100.0
        vibration = 0.15 * math.sin(2 * math.pi * 30 * t)
        bump = sum(2.5 * math.exp(-((t - c) / 0.05) ** 2) for c in (6.0, 14.0))  # e.g. a pothole
        acceleration.append((t, rng.gauss(0, 0.02) + 0.3 * bump, rng.gauss(0, 0.02) + vibration,
                             9.81 + rng.gauss(0, 0.02) + bump))
    write_csv(out / "temperature.csv", "time_s,value", [(float(t), v) for t, v in temperature])
    write_csv(out / "humidity.csv", "time_s,value", [(float(t), v) for t, v in humidity])
    write_csv(out / "acceleration.csv", "time_s,x,y,z", acceleration)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ffmpeg", default="ffmpeg")
    ap.add_argument("--out", type=Path, default=ROOT / "samples" / "input")
    ap.add_argument("--sensors-only", action="store_true")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    if not args.sensors_only:
        make_videos(args.ffmpeg, args.out)
    make_sensors(args.out)
    for f in sorted(args.out.iterdir()):
        print(f"{f.relative_to(ROOT) if f.is_relative_to(ROOT) else f}: {f.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
