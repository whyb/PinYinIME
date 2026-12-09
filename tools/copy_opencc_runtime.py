#!/usr/bin/env python3
"""Copy the OpenCC runtime whitelist needed by PinyinIME."""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

CONFIGS = ("s2t.json", "s2tw.json", "s2hk.json", "s2twp.json")
DICTIONARIES = (
    "CJK_Compatibility_Ideographs.ocd2",
    "STCharacters.ocd2",
    "STPhrases.ocd2",
    "STPhrases_GeneratedFromRegionalPhrases.ocd2",
    "TWVariants.ocd2",
    "TWVariantsPhrases.ocd2",
    "TWPhrases.ocd2",
    "HKVariants.ocd2",
    "HKVariantsPhrases.ocd2",
)


def run(config_file: Path, dictionary_dir: Path) -> None:
    command = [
        sys.executable,
        str(Path(__file__).resolve().parent / "package_opencc_runtime.py"),
        "--config",
        str(config_file),
        "--dictionary-dir",
        str(dictionary_dir),
    ]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(result.stdout + result.stderr)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--config-dir", required=True, type=Path)
    parser.add_argument("--dict-dir", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    required = [args.config_dir / name for name in CONFIGS]
    required += [args.dict_dir / name for name in DICTIONARIES]
    missing = [str(path) for path in required if not path.is_file()]
    if missing:
        raise SystemExit("missing OpenCC runtime resource(s):\n" + "\n".join(missing))

    if args.output.exists():
        shutil.rmtree(args.output)
    args.output.mkdir(parents=True)
    for path in required:
        shutil.copy2(path, args.output / path.name)
    for name in CONFIGS:
        run(args.output / name, args.output)

    total = sum((args.output / path.name).stat().st_size for path in required)
    print(f"Staged {len(required)} OpenCC runtime files ({total / 1024 / 1024:.2f} MiB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
