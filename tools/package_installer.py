#!/usr/bin/env python3
"""Append a compressed unified ZIP payload to the x86 PinyinIME installer."""
from __future__ import annotations

import argparse
import struct
import tempfile
import zipfile
from pathlib import Path

TRAILER_MAGIC = b"PYIME_SETUP_V1!!"
ARCH_BINARIES = ("PinyinIME.exe", "PinyinIMEDictService.exe",
                 "dict_compiler.exe", "uninstaller.exe")
REQUIRED = {
    "cn_dicts/symbols_v.yaml",
    "cn_dicts/symbols_caps_v.yaml",
    "cn_dicts/emoji.txt",
    "cn_dicts/others.txt",
    "cn_dicts/Twemoji.Mozilla.ttf",
    "cn_dicts/pinyin_typo.tsv",
    "cn_dicts/8105.dict.yaml",
    "cn_dicts/41448.dict.yaml",
    "cn_dicts/base.dict.yaml",
    "cn_dicts/ext.dict.yaml",
    "cn_dicts/others.dict.yaml",
    "cn_dicts/tencent.dict.yaml",
    "en_dicts/en.dict.yaml",
    "en_dicts/en_ext.dict.yaml",
    "en_dicts/cn_en.txt",
    "en_dicts/cn_en_abc.txt",
    "en_dicts/cn_en_double_pinyin.txt",
    "en_dicts/cn_en_flypy.txt",
    "en_dicts/cn_en_jiajia.txt",
    "en_dicts/cn_en_mspy.txt",
    "en_dicts/cn_en_sogou.txt",
    "en_dicts/cn_en_ziguang.txt",
    "opencc/s2t.json",
    "opencc/s2tw.json",
    "opencc/s2hk.json",
    "opencc/s2twp.json",
    "opencc/CJK_Compatibility_Ideographs.ocd2",
    "opencc/STCharacters.ocd2",
    "opencc/STPhrases.ocd2",
    "opencc/STPhrases_GeneratedFromRegionalPhrases.ocd2",
    "opencc/TWVariants.ocd2",
    "opencc/TWVariantsPhrases.ocd2",
    "opencc/TWPhrases.ocd2",
    "opencc/HKVariants.ocd2",
    "opencc/HKVariantsPhrases.ocd2",
    "professional_dicts/README.md",
    "professional_dicts/LICENSE",
    "professional_dicts/Game.tsv",
    "professional_dicts/ComputerScience.tsv",
    "TWEMOJI_LICENSE.md",
    "PinyinIMETSFx86.dll",
    "PinyinIMETSFx64.dll",
    "PinyinIMETSFarm64.dll",
    "PinyinIMETSFarm64x.dll",
    "PinyinIMEIMMx86.ime",
}
for arch in ("x86", "x64", "arm64"):
    for name in ARCH_BINARIES:
        REQUIRED.add(f"bin/{arch}/{name}")

# The unified package must carry one complete native control-plane set per OS.
EXPECTED_PE_MACHINES: dict[str, int | set[int]] = {
    **{f"bin/x86/{name}": 0x14C for name in ARCH_BINARIES},
    **{f"bin/x64/{name}": 0x8664 for name in ARCH_BINARIES},
    **{f"bin/arm64/{name}": 0xAA64 for name in ARCH_BINARIES},
    "PinyinIMETSFx86.dll": 0x14C,
    "PinyinIMETSFx64.dll": 0x8664,
    "PinyinIMETSFarm64.dll": 0xAA64,
    "PinyinIMEIMMx86.ime": 0x14C,
    # LINK /MACHINE:ARM64X emits a hybrid PE whose raw machine field varies by
    # toolchain/SDK. CI additionally asserts the linker reports ARM64X.
    "PinyinIMETSFarm64x.dll": {0x8664, 0xAA64, 0xA64E},
}


def pe_machine(path: Path) -> int:
    with path.open("rb") as handle:
        if handle.read(2) != b"MZ":
            raise SystemExit(f"payload file is not a PE image: {path}")
        handle.seek(0x3C)
        offset_bytes = handle.read(4)
        if len(offset_bytes) != 4:
            raise SystemExit(f"payload file has a truncated DOS header: {path}")
        pe_offset = struct.unpack("<I", offset_bytes)[0]
        handle.seek(pe_offset)
        if handle.read(4) != b"PE\0\0":
            raise SystemExit(f"payload file has an invalid PE header: {path}")
        machine_bytes = handle.read(2)
        if len(machine_bytes) != 2:
            raise SystemExit(f"payload file has a truncated PE machine field: {path}")
        return struct.unpack("<H", machine_bytes)[0]


def collect_files(stage: Path) -> list[tuple[str, Path]]:
    files: list[tuple[str, Path]] = []
    for path in sorted(stage.rglob("*")):
        if path.is_file():
            files.append((path.relative_to(stage).as_posix(), path))

    seen: dict[str, str] = {}
    for name, _ in files:
        key = name.lower()
        previous = seen.get(key)
        if previous is not None:
            raise SystemExit(
                f"payload contains case-colliding paths: {previous} and {name}"
            )
        seen[key] = name

    names = set(seen)
    missing = sorted(name for name in REQUIRED if name.lower() not in names)
    if missing:
        raise SystemExit(f"payload is missing required files: {', '.join(missing)}")

    files_by_name = {name.lower(): path for name, path in files}
    for name, expected in EXPECTED_PE_MACHINES.items():
        actual = pe_machine(files_by_name[name.lower()])
        allowed = expected if isinstance(expected, set) else {expected}
        if actual not in allowed:
            expected_text = "/".join(f"0x{value:04x}" for value in sorted(allowed))
            raise SystemExit(
                f"payload {name} has PE machine 0x{actual:04x}, "
                f"expected {expected_text}"
            )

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
    base_machine = pe_machine(base)
    if base_machine != 0x14C:
        raise SystemExit(
            f"setup base must be an x86 PE image (found 0x{base_machine:04x})"
        )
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
