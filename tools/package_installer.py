#!/usr/bin/env python3
"""Append a deterministic file payload to the native PinyinIME installer."""
from __future__ import annotations

import argparse
import struct
from pathlib import Path

ARCHIVE_MAGIC = b"PYIMEAR1"
TRAILER_MAGIC = b"PYIME_SETUP_V1!!"
ARCHIVE_VERSION = 1
REQUIRED = {
    "PinyinIME.exe",
    "PinyinIMETSF.dll",
    "PinyinIMEDictService.exe",
    "dict_compiler.exe",
    "uninstaller.exe",
}


def collect_files(stage: Path) -> list[tuple[str, Path]]:
    files: list[tuple[str, Path]] = []
    for path in sorted(stage.rglob("*")):
        if path.is_file():
            files.append((path.relative_to(stage).as_posix(), path))
    names = {name.lower() for name, _ in files}
    missing = sorted(name for name in REQUIRED if name.lower() not in names)
    if missing:
        raise SystemExit(f"payload is missing required files: {', '.join(missing)}")
    return files


def build_payload(stage: Path, output: Path, base: Path) -> None:
    files = collect_files(stage)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("wb") as dst:
        with base.open("rb") as src:
            while chunk := src.read(1024 * 1024):
                dst.write(chunk)
        archive_offset = dst.tell()
        dst.write(ARCHIVE_MAGIC)
        dst.write(struct.pack("<II", ARCHIVE_VERSION, len(files)))
        copied = 0
        for relative, path in files:
            encoded = relative.encode("utf-8")
            size = path.stat().st_size
            dst.write(struct.pack("<IIQ", len(encoded), 0, size))
            dst.write(encoded)
            with path.open("rb") as src:
                while chunk := src.read(1024 * 1024):
                    dst.write(chunk)
                    copied += len(chunk)
        archive_size = dst.tell() - archive_offset
        dst.write(struct.pack("<QQ16s", archive_offset, archive_size, TRAILER_MAGIC))
    print(
        f"Packaged {len(files)} files, {copied / 1024 / 1024:.2f} MiB payload "
        f"into {output} ({output.stat().st_size / 1024 / 1024:.2f} MiB)"
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", required=True, type=Path)
    parser.add_argument("--stage", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    if not args.base.is_file():
        raise SystemExit(f"installer base does not exist: {args.base}")
    if not args.stage.is_dir():
        raise SystemExit(f"payload stage does not exist: {args.stage}")
    build_payload(args.stage, args.output, args.base)
    print(f"PinyinIME version: {args.version}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
