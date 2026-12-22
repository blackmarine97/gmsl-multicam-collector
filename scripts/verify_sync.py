#!/usr/bin/env python3
"""Independent verification of multi-channel synchronization from output files.

Does NOT trust the collector's own statistics. It recomputes everything from
the raw per-channel capture timestamps:

  1. Inter-channel skew of every complete set (sync log)           -> <= threshold
  2. Logged skew equals recomputed skew                            -> log is honest
  3. Per-frame timestamps and segments match the sync log          -> files = log
  4. Every set lands in the same segment index on all channels     -> aligned split
  5. Every segment starts with a keyframe                          -> independently decodable
  6. Per-channel frame period / jitter                              -> configured fps range
  7. Video segments were recorded at all                            -> not a log without files

Usage:  scripts/verify_sync.py <output_dir> [--threshold-ms 2] [--min-complete 0.95] [--json report.json]
                               [--min-fps N] [--max-fps N]
Exit code 0 = PASS, 1 = FAIL, 2 = bad input.
"""
from __future__ import annotations

import argparse
import csv
import json
import statistics
import sys
from collections import defaultdict
from pathlib import Path

from run_dir import resolve_run, segment_of, sync_log_files

HIST_EDGES_US = [0, 250, 500, 750, 1000, 1250, 1500, 1750, 2000]


def percentile(sorted_values: list[float], p: float) -> float:
    if not sorted_values:
        return 0.0
    k = max(0, min(len(sorted_values) - 1, round(p / 100.0 * (len(sorted_values) - 1))))
    return sorted_values[k]


def histogram(values_us: list[float]) -> list[tuple[str, int]]:
    rows = []
    for lo, hi in zip(HIST_EDGES_US, HIST_EDGES_US[1:]):
        rows.append((f"{lo:>5}-{hi:<5}us", sum(1 for v in values_us if lo <= v < hi)))
    rows.append((f"  >={HIST_EDGES_US[-1]}us ", sum(1 for v in values_us if v >= HIST_EDGES_US[-1])))
    return rows


def read_csv(path: Path) -> list[dict]:
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def fps_range(run: Path, min_fps: float | None, max_fps: float | None) -> tuple[float, float]:
    """The frame-rate window the run was configured for: a 60 fps run is not a failure."""
    video = {}
    config = run / "config_used.json"
    if config.exists():
        try:
            video = json.loads(config.read_text()).get("video", {})
        except (OSError, ValueError):
            video = {}
    return (min_fps if min_fps is not None else float(video.get("minFps", 20.0)),
            max_fps if max_fps is not None else float(video.get("maxFps", 30.0)))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output_dir", type=Path)
    ap.add_argument("--threshold-ms", type=float, default=2.0)
    ap.add_argument("--min-complete", type=float, default=0.95, help="minimum ratio of complete sets")
    ap.add_argument("--json", type=Path, help="write machine-readable report here")
    ap.add_argument("--min-fps", type=float, help="default: video.minFps of the run's config_used.json, else 20")
    ap.add_argument("--max-fps", type=float, help="default: video.maxFps of the run's config_used.json, else 30")
    args = ap.parse_args()

    out: Path = resolve_run(args.output_dir)
    logs = sync_log_files(out)
    if not logs:
        print(f"error: no sync log in {out / 'sync'}", file=sys.stderr)
        return 2

    threshold_ns = int(args.threshold_ms * 1e6)
    rows = []
    log_segment: dict[int, int] = {}  # set -> segment of the log file that lists it
    for log in logs:
        part = read_csv(log)
        rows += part
        if (index := segment_of(log)) is not None:
            log_segment.update((int(r["set_id"]), index) for r in part)
    channels = sorted(int(k[2:-6]) for k in rows[0].keys() if k.startswith("ch") and k.endswith("_ts_ns")) if rows else []
    checks: list[tuple[str, bool, str]] = []

    # --- 1 + 2: skew from raw timestamps ------------------------------------
    skews_us: list[float] = []
    violations: list[tuple[int, float]] = []
    log_mismatch = 0
    set_ts: dict[int, dict[int, int]] = {}
    complete = 0
    for r in rows:
        sid = int(r["set_id"])
        ts = {ch: int(r[f"ch{ch}_ts_ns"]) for ch in channels if r[f"ch{ch}_ts_ns"]}
        set_ts[sid] = ts
        if r["complete"] != "1":
            continue
        complete += 1
        skew = max(ts.values()) - min(ts.values())
        skews_us.append(skew / 1000.0)
        if skew > threshold_ns:
            violations.append((sid, skew / 1000.0))
        if abs(float(r["skew_us"]) - skew / 1000.0) > 0.01:
            log_mismatch += 1

    total = len(rows)
    ratio = complete / total if total else 0.0
    s = sorted(skews_us)
    checks.append((f"complete sets within {args.threshold_ms} ms", not violations and complete > 0,
                   f"{complete - len(violations)}/{complete} in spec, max {max(s, default=0):.1f} us"))
    checks.append((f"complete-set ratio >= {args.min_complete:.0%}", ratio >= args.min_complete,
                   f"{complete}/{total} = {ratio:.2%} (partial sets = frames lost on a link)"))
    checks.append(("logged skew == recomputed skew", log_mismatch == 0, f"{log_mismatch} mismatches"))

    # --- 3 + 4 + 5: per-segment files ----------------------------------------
    seg_path = out / "segments.csv"
    # A write that failed on a full disk can leave a fragment row: skip rows that are not whole.
    segments = [seg for seg in (read_csv(seg_path) if seg_path.exists() else [])
                if seg.get("starts_with_keyframe") in ("0", "1") and (seg.get("channel") or "").isdigit()]
    set_segment: dict[int, dict[int, int]] = defaultdict(dict)  # set -> {channel: segment}
    ts_mismatch = 0
    frames_checked = 0
    per_channel_ts: dict[int, list[int]] = defaultdict(list)
    not_key = [seg["file"] for seg in segments if seg["starts_with_keyframe"] != "1"]
    # Removed on purpose by the storage limit: gone, but not missing.
    deleted_path = out / "deleted_segments.csv"
    deleted = {row["file"] for row in read_csv(deleted_path)} if deleted_path.exists() else set()
    for seg in segments:
        if seg["file"] in deleted:
            continue
        ch, idx = int(seg["channel"]), int(seg["index"])
        frames_csv = (out / seg["file"]).with_suffix(".frames.csv")
        if not frames_csv.exists():
            ts_mismatch += 1
            continue
        for fr in read_csv(frames_csv):
            sid, cap = int(fr["set_id"]), int(fr["capture_ts_ns"])
            set_segment[sid][ch] = idx
            per_channel_ts[ch].append(cap)
            frames_checked += 1
            if set_ts.get(sid, {}).get(ch) != cap or log_segment.get(sid, idx) != idx:
                ts_mismatch += 1
    misaligned = [sid for sid, m in set_segment.items() if len(set(m.values())) > 1]
    # Without this, a run whose video never reached the disk (every write failed, or
    # recording stopped before the first segment closed) passed on the sync log alone.
    kept = [seg for seg in segments if seg["file"] not in deleted]
    checks.append(("video segments recorded", bool(kept) and frames_checked > 0,
                   f"{len(kept)} segment files, {frames_checked} frames"))
    if segments:
        checks.append(("frame files agree with sync log", ts_mismatch == 0,
                       f"{frames_checked} frames cross-checked, {ts_mismatch} mismatches, "
                       f"{len(deleted)} segment files removed by retention"))
        checks.append(("segments aligned across channels", not misaligned,
                       f"{len(set(int(x['index']) for x in segments))} segments x {len(channels)} ch, "
                       f"{len(misaligned)} sets split across segment boundaries"))
        checks.append(("every segment starts with a keyframe", not not_key, f"{len(not_key)} bad: {not_key[:3]}"))

    # --- 6: frame period per channel ------------------------------------------
    period_info = {}
    for ch, values in sorted(per_channel_ts.items()):
        values.sort()
        deltas = [(b - a) / 1e6 for a, b in zip(values, values[1:])]
        if len(deltas) > 2:
            med = statistics.median(deltas)
            # Rate = mean period without the gaps lost frames leave. The median alone is off
            # when periods alternate (e.g. 32/42 ms from a 30 fps stream paced in 10 ms steps).
            mean = statistics.fmean(d for d in deltas if d <= 1.5 * med)
            period_info[ch] = {"median_ms": round(med, 3), "fps": round(1000.0 / mean, 2),
                               "stdev_ms": round(statistics.pstdev([d for d in deltas if d < 1.5 * med]), 3)}
    if period_info:
        min_fps, max_fps = fps_range(out, args.min_fps, args.max_fps)
        fps_ok = all(min_fps - 0.5 <= v["fps"] <= max_fps + 0.5 for v in period_info.values())
        checks.append((f"per-channel frame rate in {min_fps:g}..{max_fps:g} fps", fps_ok,
                       ", ".join(f"ch{c}={v['fps']}" for c, v in period_info.items())))

    # --- report ----------------------------------------------------------------
    print(f"Sync verification: {out}")
    print(f"  channels: {channels}   sets: {total}   complete: {complete}   partial: {total - complete}")
    print(f"  skew (complete sets): mean {statistics.fmean(s) if s else 0:.1f} us  p50 {percentile(s, 50):.1f}  "
          f"p95 {percentile(s, 95):.1f}  p99 {percentile(s, 99):.1f}  max {max(s, default=0):.1f} us")
    print("  skew histogram:")
    peak = max((n for _, n in histogram(s)), default=1) or 1
    for label, n in histogram(s):
        print(f"    {label} {n:>6}  {'#' * round(40 * n / peak)}")
    for ch, info in period_info.items():
        print(f"  ch{ch}: period median {info['median_ms']} ms ({info['fps']} fps), jitter sd {info['stdev_ms']} ms")
    print()
    for name, ok, detail in checks:
        print(f"  [{'PASS' if ok else 'FAIL'}] {name}: {detail}")
    if violations:
        print(f"  first violations: {violations[:5]}")
    passed = all(ok for _, ok, _ in checks)
    print(f"\nRESULT: {'PASS' if passed else 'FAIL'}")

    if args.json:
        args.json.write_text(json.dumps({
            "passed": passed, "sets": total, "completeSets": complete, "thresholdMs": args.threshold_ms,
            "skewUs": {"mean": statistics.fmean(s) if s else 0, "p50": percentile(s, 50), "p99": percentile(s, 99),
                       "max": max(s, default=0)},
            "checks": [{"name": n, "passed": ok, "detail": d} for n, ok, d in checks],
            "channels": period_info}, indent=2))
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
