#!/usr/bin/env python3
"""Structural check of the H.264 segments without a decoder.

For every file in segments.csv: parse Annex-B NAL units, verify the segment
starts with SPS + PPS + IDR, and count pictures (slices with first_mb == 0)
against the frames recorded in the manifest.

Usage: scripts/inspect_h264.py <output_dir>      (exit 1 on any problem)
If ffprobe is installed, also try:
  ffprobe -v error -count_frames -show_entries stream=nb_read_frames,width,height <file.h264>
"""
from __future__ import annotations

import csv
import sys
from collections import Counter
from pathlib import Path

NAL_NAMES = {1: "slice", 5: "IDR", 6: "SEI", 7: "SPS", 8: "PPS", 9: "AUD"}


def inspect(path: Path) -> tuple[list[int], int]:
    data = path.read_bytes()
    types, pictures = [], 0
    pos = 0
    while (pos := data.find(b"\x00\x00\x01", pos)) >= 0 and pos + 4 < len(data):
        t = data[pos + 3] & 0x1F
        types.append(t)
        # first_mb_in_slice is ue(v); value 0 is coded as a single '1' bit.
        if t in (1, 5) and data[pos + 4] & 0x80:
            pictures += 1
        pos += 4
    return types, pictures


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    out = Path(sys.argv[1])
    problems = 0
    with open(out / "segments.csv", newline="") as f:
        segments = list(csv.DictReader(f))
    for seg in segments:
        path = out / seg["file"]
        types, pictures = inspect(path)
        expected = int(seg["frames"])
        first_slice = next((t for t in types if t in (1, 5)), None)
        ok = types[:2] == [7, 8] and first_slice == 5 and pictures == expected
        problems += not ok
        counts = Counter(NAL_NAMES.get(t, str(t)) for t in types)
        print(f"[{'OK ' if ok else 'BAD'}] {seg['file']}: {path.stat().st_size:>9} B, pictures {pictures}/{expected}, "
              f"IDR slices {counts.get('IDR', 0)}, NAL {dict(counts)}")
    print(f"\n{len(segments) - problems}/{len(segments)} segments OK")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
