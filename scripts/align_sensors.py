#!/usr/bin/env python3
"""Attach the nearest sample of every sensor to each synchronized video set.

Video and sensors share one monotonic clock, so aligning them needs no offset
estimation: this is the payoff of that design decision. Writes one row per set:

  set_id, reference_ts_ns, <sensor>_dt_ms, <sensor>_<field>...

and reports how far the nearest sample was. dt is sensor time minus frame time.

Usage: scripts/align_sensors.py <output_dir> [--out aligned_sensors.csv]
                                [--max-dt-ms imu0=10,temp0=1000,humidity0=1000]
Exit code 1 if a limit from --max-dt-ms is exceeded, 2 on missing input.
"""
from __future__ import annotations

import argparse
import bisect
import csv
import re
import sys
from pathlib import Path

from run_dir import resolve_run, sync_log_files


def load_sensors(sensor_dir: Path) -> dict[str, tuple[list[str], list[int], list[list[str]]]]:
    """sensor id -> (field names, sorted timestamps, value rows), across all its segment files."""
    sensors: dict[str, tuple[list[str], list[int], list[list[str]]]] = {}
    for path in sorted(sensor_dir.glob("*_seg*.csv")):
        match = re.match(r"(.+)_seg\d+$", path.stem)
        if not match:
            continue
        with open(path, newline="") as f:
            reader = csv.reader(f)
            header = next(reader, None)
            if not header:
                continue
            fields, stamps, values = sensors.setdefault(match[1], (header[1:], [], []))
            for row in reader:
                stamps.append(int(row[0]))
                values.append(row[1:])
    for fields, stamps, values in sensors.values():
        order = sorted(range(len(stamps)), key=stamps.__getitem__)
        stamps[:] = [stamps[i] for i in order]
        values[:] = [values[i] for i in order]
    return sensors


def nearest(stamps: list[int], ts: int) -> int:
    i = bisect.bisect_left(stamps, ts)
    if i == 0:
        return 0
    if i == len(stamps):
        return len(stamps) - 1
    return i if stamps[i] - ts < ts - stamps[i - 1] else i - 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("output_dir", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--max-dt-ms", default="", help="limits per sensor, e.g. imu0=10,temp0=1000")
    args = ap.parse_args()
    args.output_dir = resolve_run(args.output_dir)

    logs = sync_log_files(args.output_dir)
    sensors = load_sensors(args.output_dir / "sensors")
    if not logs or not sensors:
        print(f"error: need sync log and sensor CSV files in {args.output_dir}", file=sys.stderr)
        return 2
    limits = {k: float(v) for k, v in (item.split("=") for item in args.max_dt_ms.split(",") if item)}

    names = sorted(sensors)
    output = args.out or args.output_dir / "aligned_sensors.csv"
    max_dt = dict.fromkeys(names, 0.0)
    rows = 0
    with open(output, "w", newline="") as dst:
        writer = csv.writer(dst)
        header = ["set_id", "reference_ts_ns"]
        for name in names:
            header.append(f"{name}_dt_ms")
            header += [f"{name}_{field}" for field in sensors[name][0]]
        writer.writerow(header)
        for row in (r for log in logs for r in csv.DictReader(log.read_text().splitlines())):
            ts = int(row["reference_ts_ns"])
            out_row: list[object] = [row["set_id"], ts]
            for name in names:
                _, stamps, values = sensors[name]
                i = nearest(stamps, ts)
                dt = (stamps[i] - ts) / 1e6
                max_dt[name] = max(max_dt[name], abs(dt))
                out_row.append(f"{dt:.3f}")
                out_row += values[i]
            writer.writerow(out_row)
            rows += 1

    print(f"{output}: {rows} sets")
    failed = False
    for name in names:
        limit = limits.get(name)
        over = limit is not None and max_dt[name] > limit
        failed |= over
        verdict = "" if limit is None else (" FAIL" if over else " ok")
        print(f"  {name}: {len(sensors[name][1])} samples, worst |dt| {max_dt[name]:.2f} ms{verdict}")
    # A limit for a sensor that wrote nothing is a failure, not a pass by default.
    for name in sorted(set(limits) - set(names)):
        print(f"  {name}: no data recorded FAIL")
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
