#!/usr/bin/env python3
"""Append a compressed ZIP payload to the native PinyinIME installer."""
from __future__ import annotations

import argparse
import struct
import tempfile
import zipfile
from pathlib import Path

TRAILER_MAGIC = b"PYIME_SETUP_V1!!"
REQUIRED = {
    "PinyinIME.exe",
    "PinyinIMETSF.dll",
    "PinyinIMEDictService.exe",
    "dict_compiler.exe",
    "uninstaller.exe",
    "cn_dicts/symbols_v.yaml",
    "cn_dicts/symbols_caps_v.yaml",
    "cn_dicts/emoji.txt",
    "cn_dicts/others.txt",
    "cn_dicts/Twemoji.Mozilla.ttf",
    "professional_dicts/README.md",
    "professional_dicts/LICENSE",
    "professional_dicts/Game.tsv",
    "professional_dicts/ComputerScience.tsv",
    "TWEMOJI_LICENSE.md",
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
    professional_tsv = [
        name for name, _ in files
        if name.startswith("professional_dicts/") and name.lower().endswith(".tsv")
    ]
    if len(professional_tsv) != 49:
        raise SystemExit(
            f"payload must contain 49 professional dictionary TSVs (found {len(professional_tsv)})"
        )
    return files


def build_payload(stage: Path, output: Path, base: Path) -> None:
    files = collect_files(stage)
    output.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.NamedTemporaryFile(suffix=".zip", delete=False) as temp:
        zip_path = Path(temp.name)
    try:
        with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_DEFLATED,
                             compresslevel=9) as archive:
            for relative, path in files:
                archive.write(path, arcname=relative)

        raw_size = sum(path.stat().st_size for _, path in files)
        zip_size = zip_path.stat().st_size
        with output.open("wb") as dst:
            with base.open("rb") as src:
                while chunk := src.read(1024 * 1024):
                    dst.write(chunk)
            archive_offset = dst.tell()
            with zip_path.open("rb") as src:
                while chunk := src.read(1024 * 1024):
                    dst.write(chunk)
            dst.write(struct.pack("<QQ16s", archive_offset, zip_size, TRAILER_MAGIC))
    finally:
        zip_path.unlink(missing_ok=True)

    ratio = (1.0 - zip_size / raw_size) * 100 if raw_size else 0
    print(
        f"Packaged {len(files)} files: {raw_size / 1024 / 1024:.2f} MiB raw -> "
        f"{zip_size / 1024 / 1024:.2f} MiB ZIP ({ratio:.1f}% saved); "
        f"setup={output.stat().st_size / 1024 / 1024:.2f} MiB"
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
