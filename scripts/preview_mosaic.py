#!/usr/bin/env python3
"""Combine one segment of every channel into a single side-by-side video.

Each test pattern contains a white box that moves in step with the frame counter,
so in the mosaic all boxes must move together: synchronization you can see.

Usage: scripts/preview_mosaic.py <output_dir> [--segment 0] [--out mosaic.mp4] [--scale 640]
Requires ffmpeg on PATH (with libx264).
"""
from __future__ import annotations

import argparse
import csv
import math
import shutil
import subprocess
import sys
from pathlib import Path

from run_dir import resolve_run


def layout(count: int, width: int, height: int) -> str:
    """xstack layout: a grid as close to square as possible."""
    columns = math.ceil(math.sqrt(count))
    cells = []
    for i in range(count):
        cells.append(f"{(i % columns) * width}_{(i // columns) * height}")
    return "|".join(cells)


def build_command(files: list[Path], output: Path, width: int, height: int) -> list[str]:
    command = ["ffmpeg", "-v", "error", "-y"]
    for f in files:
        command += ["-i", str(f)]
    scaled = "".join(f"[{i}:v]scale={width}:{height},setsar=1[v{i}];" for i in range(len(files)))
    if len(files) == 1:
        graph = f"{scaled}[v0]copy[out]"
    else:
        inputs = "".join(f"[v{i}]" for i in range(len(files)))
        graph = f"{scaled}{inputs}xstack=inputs={len(files)}:layout={layout(len(files), width, height)}[out]"
    return command + ["-filter_complex", graph, "-map", "[out]", "-c:v", "libx264", "-preset", "veryfast",
                      "-pix_fmt", "yuv420p", str(output)]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output_dir", type=Path)
    ap.add_argument("--segment", type=int, default=0)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--scale", type=int, default=640, help="width of each tile in pixels")
    args = ap.parse_args()
    args.output_dir = resolve_run(args.output_dir)

    if shutil.which("ffmpeg") is None:
        print("error: ffmpeg not found on PATH", file=sys.stderr)
        return 2
    with open(args.output_dir / "segments.csv", newline="") as f:
        rows = [r for r in csv.DictReader(f) if int(r["index"]) == args.segment]
    rows.sort(key=lambda r: int(r["channel"]))
    files = [args.output_dir / r["file"] for r in rows]
    missing = [str(f) for f in files if not f.exists()]
    if not files or missing:
        print(f"error: segment {args.segment} not available ({missing or 'not in segments.csv'})", file=sys.stderr)
        return 2

    output = args.out or args.output_dir / f"mosaic_seg{args.segment:06d}.mp4"
    width = args.scale - args.scale % 2
    height = (width * 9 // 16) & ~1
    p = subprocess.run(build_command(files, output, width, height), capture_output=True, text=True)
    if p.returncode != 0:
        print(p.stderr, file=sys.stderr)
        return 1
    print(f"{output}: {len(files)} channels, segment {args.segment}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
