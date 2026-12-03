"""Finds the recording to look at inside a collector output directory."""
from __future__ import annotations

from pathlib import Path


def resolve_run(path: Path) -> Path:
    """`path` may be one run, or the output directory holding run_* directories (newest is used).

    run_<UTC time> names sort in start order.
    """
    runs = sorted(p for p in path.glob("run_*") if p.is_dir())
    return runs[-1] if runs else path
