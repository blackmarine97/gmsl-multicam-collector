#!/usr/bin/env python3
"""Structural check of the recorded segments without a decoder.

For every file in segments.csv, raw .h264 or .mp4: walk the NAL units, verify the
segment can be decoded on its own (parameter sets + IDR first), and count pictures
(slices with first_mb == 0) against the frames recorded in the manifest. Files
removed by the storage limit (deleted_segments.csv) are skipped.

Usage: scripts/inspect_h264.py <output_dir>      (exit 1 on any problem)
If ffprobe is installed, also try:
  ffprobe -v error -count_frames -show_entries stream=nb_read_frames,width,height <file>
"""
from __future__ import annotations

import csv
import struct
import sys
from collections import Counter
from pathlib import Path

from run_dir import resolve_run

NAL_NAMES = {1: "slice", 5: "IDR", 6: "SEI", 7: "SPS", 8: "PPS", 9: "AUD"}


def count_picture(nal_type: int, first_payload_byte: int) -> bool:
    # first_mb_in_slice is ue(v); value 0 is coded as a single '1' bit.
    return nal_type in (1, 5) and bool(first_payload_byte & 0x80)


def inspect_annex_b(data: bytes) -> tuple[list[int], int]:
    types, pictures = [], 0
    pos = 0
    while (pos := data.find(b"\x00\x00\x01", pos)) >= 0 and pos + 4 < len(data):
        t = data[pos + 3] & 0x1F
        types.append(t)
        pictures += count_picture(t, data[pos + 4])
        pos += 4
    return types, pictures


def top_level_boxes(data: bytes) -> dict[bytes, tuple[int, int]]:
    """Box type -> (payload offset, end). Raises ValueError on a broken layout."""
    boxes, pos = {}, 0
    while pos + 8 <= len(data):
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        header = 8
        if size == 1:
            size = struct.unpack(">Q", data[pos + 8:pos + 16])[0]
            header = 16
        if size < header or pos + size > len(data):
            raise ValueError(f"bad box {kind!r} at {pos}")
        boxes[kind] = (pos + header, pos + size)
        pos += size
    if pos != len(data):
        raise ValueError("trailing bytes after the last box")
    return boxes


def inspect_mp4(data: bytes, expected: int) -> tuple[list[int], int, str]:
    """Returns NAL types of all samples, picture count and a problem description (empty = fine)."""
    boxes = top_level_boxes(data)
    if not all(k in boxes for k in (b"ftyp", b"mdat", b"moov")):
        return [], 0, f"missing boxes, found {sorted(boxes)}"
    types, pictures = [], 0
    moov = data[boxes[b"moov"][0]:boxes[b"moov"][1]]
    if b"avcC" not in moov:
        return types, pictures, "no avcC (parameter sets) in moov"
    stsz = moov.find(b"stsz")
    samples = struct.unpack(">I", moov[stsz + 12:stsz + 16])[0]
    if samples != expected:
        return types, pictures, f"stsz has {samples} samples"
    # mdat also holds the fragment headers written while recording, so go by the index.
    co64 = moov.find(b"co64")
    if co64 < 0 or struct.unpack(">I", moov[co64 + 8:co64 + 12])[0] != samples:
        return types, pictures, "co64 does not list every sample"
    sizes = struct.unpack(f">{samples}I", moov[stsz + 16:stsz + 16 + 4 * samples])
    offsets = struct.unpack(f">{samples}Q", moov[co64 + 12:co64 + 12 + 8 * samples])
    mdat_start, mdat_end = boxes[b"mdat"]
    for i, (pos, size) in enumerate(zip(offsets, sizes)):
        end = pos + size
        if pos < mdat_start or end > mdat_end:
            return types, pictures, f"sample {i} lies outside mdat"
        while pos + 5 <= end:
            length = struct.unpack(">I", data[pos:pos + 4])[0]
            t = data[pos + 4] & 0x1F
            types.append(t)
            if length >= 2:
                pictures += count_picture(t, data[pos + 5])
            pos += 4 + length
        if pos != end:
            return types, pictures, f"NAL lengths do not add up in sample {i}"
    return types, pictures, ""


def check_segment(path: Path, expected: int) -> tuple[bool, str]:
    data = path.read_bytes()
    if path.suffix == ".mp4":
        try:
            types, pictures, problem = inspect_mp4(data, expected)
        except (ValueError, struct.error) as e:
            return False, str(e)
        first_slice = next((t for t in types if t in (1, 5)), None)
        ok = not problem and first_slice == 5 and pictures == expected
    else:
        types, pictures = inspect_annex_b(data)
        first_slice = next((t for t in types if t in (1, 5)), None)
        problem = ""
        ok = types[:2] == [7, 8] and first_slice == 5 and pictures == expected
    counts = Counter(NAL_NAMES.get(t, str(t)) for t in types)
    detail = f"{len(data):>9} B, pictures {pictures}/{expected}, IDR slices {counts.get('IDR', 0)}, NAL {dict(counts)}"
    return ok, f"{detail} {problem}".rstrip()


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    out = resolve_run(Path(sys.argv[1]))
    print(f"Inspecting {out}")
    with open(out / "segments.csv", newline="") as f:
        # A write that failed on a full disk can leave a fragment row: skip rows that are not whole.
        segments = [row for row in csv.DictReader(f) if (row.get("frames") or "").isdigit() and row.get("file")]
    deleted_path = out / "deleted_segments.csv"
    deleted = set()
    if deleted_path.exists():
        with open(deleted_path, newline="") as f:
            deleted = {row["file"] for row in csv.DictReader(f)}

    problems = checked = 0
    for seg in segments:
        if seg["file"] in deleted:
            continue
        checked += 1
        path = out / seg["file"]
        if not path.exists():
            ok, detail = False, "file is missing"
        else:
            ok, detail = check_segment(path, int(seg["frames"]))
        problems += not ok
        print(f"[{'OK ' if ok else 'BAD'}] {seg['file']}: {detail}")
    suffix = f" ({len(deleted)} removed by retention)" if deleted else ""
    print(f"\n{checked - problems}/{checked} segments OK{suffix}")
    if checked == 0:
        print("FAIL: no segment to inspect (nothing recorded, or every segment deleted)")
        return 1
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
