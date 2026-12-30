#!/usr/bin/env python3
"""Merge per-architecture payload stages into one unified installer payload."""
from __future__ import annotations

import argparse
import shutil
from pathlib import Path


def find_stage_root(root: Path) -> Path:
    """Tolerate artifact downloads that wrap the stage in one directory."""
    current = root
    for _ in range(6):
        if any((current / marker).exists()
               for marker in ("bin", "components", "cn_dicts", "opencc")):
            return current
        children = [child for child in current.iterdir() if child.is_dir()]
        if len(children) != 1:
            break
        current = children[0]
    return current


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--stage", action="append", required=True, type=Path)
    args = parser.parse_args()

    output = args.output.resolve()
    raw_stages = [stage.resolve() for stage in args.stage]
    for stage in raw_stages:
        if not stage.is_dir():
            raise SystemExit(f"stage directory does not exist: {stage}")
    stages = [find_stage_root(stage) for stage in raw_stages]
    for stage in stages:
        if output == stage:
            raise SystemExit("merge output must differ from every input stage")

    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True, exist_ok=True)

    seen: dict[str, Path] = {}
    copied = 0
    for stage in stages:
        for source in sorted(stage.rglob("*")):
            if not source.is_file():
                continue
            relative = source.relative_to(stage)
            key = relative.as_posix().lower()
            if key in seen:
                raise SystemExit(
                    f"duplicate payload path from {stage}: {relative} "
                    f"(already provided by {seen[key]})"
                )
            seen[key] = stage
            target = output / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
            copied += 1

    print(f"Merged {copied} payload files into {output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
