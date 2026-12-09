#!/usr/bin/env python3
"""Validate that an OpenCC JSON config only references staged resources."""
from __future__ import annotations

import argparse
import json
from pathlib import Path


def resource_names(value: object) -> set[str]:
    names: set[str] = set()
    if isinstance(value, dict):
        for key, item in value.items():
            if key == "file" and isinstance(item, str):
                names.add(item)
            else:
                names.update(resource_names(item))
    elif isinstance(value, list):
        for item in value:
            names.update(resource_names(item))
    return names


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--config", required=True, type=Path)
    parser.add_argument("--dictionary-dir", required=True, type=Path)
    args = parser.parse_args()
    with args.config.open(encoding="utf-8") as stream:
        config = json.load(stream)
    missing = sorted(
        name for name in resource_names(config)
        if not (args.dictionary_dir / name).is_file()
    )
    if missing:
        raise SystemExit(
            f"OpenCC config {args.config.name} references missing resources: "
            + ", ".join(missing)
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
