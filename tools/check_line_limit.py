#!/usr/bin/env python3
"""Reject tracked text files longer than 700 lines."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path

LIMIT = 700


def tracked_files(root: Path) -> list[Path]:
    output = subprocess.check_output(["git", "ls-files", "-z"], cwd=root)
    return [root / raw.decode() for raw in output.split(b"\0") if raw]


def line_count(path: Path) -> int | None:
    data = path.read_bytes()
    if b"\0" in data:
        return None
    count = data.count(b"\n")
    if data and not data.endswith(b"\n"):
        count += 1
    return count


def main() -> int:
    root = Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    violations = []
    for path in tracked_files(root):
        count = line_count(path)
        if count is not None and count > LIMIT:
            violations.append((path.relative_to(root), count))
    for path, count in violations:
        print(f"{path}: {count} lines (limit {LIMIT})", file=sys.stderr)
    if violations:
        return 1
    print(f"line limit: all tracked text files <= {LIMIT} lines")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
