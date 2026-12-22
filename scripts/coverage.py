#!/usr/bin/env python3
"""Line coverage of src/ by the C++ unit and integration tests.

    python3 scripts/coverage.py [--build DIR] [--min PERCENT]

Builds a separate tree with -DGMSL_ENABLE_COVERAGE=ON, runs ctest and adds up
gcov's counts. Needs only GCC's own gcov. A header compiled into several files
counts once: a line is covered if any of them ran it.
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def gcov(gcda: Path) -> list[dict]:
    out = subprocess.run(["gcov", "--json-format", "--stdout", str(gcda)], cwd=gcda.parent,
                         capture_output=True, text=True, check=True).stdout
    return [f for line in out.splitlines() if line.strip() for f in json.loads(line)["files"]]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", type=Path, default=ROOT / "build-coverage")
    ap.add_argument("--min", type=float, default=0.0, help="fail below this total percentage")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()
    build = args.build.resolve()

    subprocess.run(["cmake", "-S", ROOT, "-B", build, "-DCMAKE_BUILD_TYPE=Debug", "-DGMSL_ENABLE_COVERAGE=ON"],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["cmake", "--build", build, f"-j{args.jobs}"], check=True, stdout=subprocess.DEVNULL)
    for old in build.rglob("*.gcda"):  # counts add up over runs
        old.unlink()
    subprocess.run(["ctest", "--test-dir", build, "--output-on-failure", "--timeout", "120",
                    f"-j{min(args.jobs, 4)}"], check=True)

    lines: dict[Path, dict[int, bool]] = defaultdict(dict)
    with ThreadPoolExecutor(args.jobs) as pool:
        for files in pool.map(gcov, build.rglob("*.gcda")):
            for f in files:
                path = Path(os.path.normpath(build / f["file"]))
                if ROOT / "src" not in path.parents:
                    continue
                for line in f["lines"]:
                    n = line["line_number"]
                    lines[path][n] = lines[path].get(n, False) or line["count"] > 0
    if not lines:
        print("error: no coverage data for src/", file=sys.stderr)
        return 2

    modules: dict[str, list[int]] = defaultdict(lambda: [0, 0])
    print(f"\n{'file':<44}{'lines':>7}{'covered':>9}")
    for path, seen in sorted(lines.items()):
        rel = path.relative_to(ROOT / "src")
        hit = sum(seen.values())
        print(f"{rel.as_posix():<44}{len(seen):>7}{hit / len(seen):>9.1%}")
        for key in (rel.parts[0] if len(rel.parts) > 1 else "(top)", "TOTAL"):
            modules[key][0] += hit
            modules[key][1] += len(seen)
    total = modules.pop("TOTAL")
    print()
    for name, (hit, n) in [*sorted(modules.items()), ("TOTAL", total)]:
        print(f"{name:<44}{n:>7}{hit / n:>9.1%}")
    percent = 100.0 * total[0] / total[1]
    if percent < args.min:
        print(f"error: {percent:.1f}% is below the required {args.min:g}%", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
