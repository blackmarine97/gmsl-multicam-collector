"""Finds the recording to look at inside a collector output directory."""
from __future__ import annotations

from pathlib import Path


def resolve_run(path: Path) -> Path:
    """`path` may be one run, or the output directory holding run_* directories (newest is used).

    run_<UTC time> names sort in start order.
    """
    runs = sorted(p for p in path.glob("run_*") if p.is_dir())
    return runs[-1] if runs else path


def sync_log_files(run: Path) -> list[Path]:
    """The run's sync logs in segment order: sync/sync_log_seg<N>.csv, or the single
    sync_log.csv of recordings made before the log was split."""
    files = sorted((run / "sync").glob("sync_log_seg*.csv"))
    single = run / "sync_log.csv"
    return files or ([single] if single.exists() else [])


def segment_of(file: Path) -> int | None:
    """Segment number in a file name such as sync_log_seg000012.csv."""
    digits = file.stem.rpartition("_seg")[2]
    return int(digits) if digits.isdigit() else None
