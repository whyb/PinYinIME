#!/usr/bin/env python3
"""Verify the PE machine type of a PinyinIME build artifact."""
from __future__ import annotations

import argparse
import struct
from pathlib import Path

MACHINES = {
    "x86": {0x14C},
    "x64": {0x8664},
    "arm64": {0xAA64},
    "arm64x": {0x8664, 0xAA64, 0xA64E},
}


def pe_machine(path: Path) -> int:
    with path.open("rb") as handle:
        if handle.read(2) != b"MZ":
            raise SystemExit(f"not a PE image: {path}")
        handle.seek(0x3C)
        offset = struct.unpack("<I", handle.read(4))[0]
        handle.seek(offset)
        if handle.read(4) != b"PE\0\0":
            raise SystemExit(f"invalid PE header: {path}")
        return struct.unpack("<H", handle.read(2))[0]


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("path", type=Path)
    parser.add_argument("--machine", required=True, choices=sorted(MACHINES))
    args = parser.parse_args()
    actual = pe_machine(args.path)
    allowed = MACHINES[args.machine]
    if actual not in allowed:
        expected = "/".join(f"0x{value:04x}" for value in sorted(allowed))
        raise SystemExit(
            f"{args.path} has PE machine 0x{actual:04x}, expected {expected}"
        )
    print(f"{args.path}: PE machine 0x{actual:04x} ({args.machine})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
