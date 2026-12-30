#!/usr/bin/env python3
"""Cross-build x86/x64/ARM64/ARM64X and package one unified x86 setup."""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path


def run(command: list[str]) -> None:
    print("+", " ".join(command), flush=True)
    subprocess.run(command, check=True)


def cmake_path() -> str:
    value = shutil.which("cmake")
    if not value:
        raise SystemExit("cmake.exe was not found on PATH")
    return value


def python_path() -> str:
    return sys.executable


def configure(source: Path, build: Path, generator: str, platform: str,
              version: str, extra: list[str]) -> None:
    run([
        cmake_path(), "-S", str(source), "-B", str(build),
        "-G", generator, "-A", platform,
        f"-DPINYINIME_DISPLAY_VERSION={version}",
        *extra,
    ])


def build(build_dir: Path, config: str, target: str) -> None:
    run([
        cmake_path(), "--build", str(build_dir),
        "--config", config, "--target", target,
    ])


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--generator", default="Visual Studio 17 2022")
    parser.add_argument("--config", default="Release")
    parser.add_argument("--build-root", default="build/arch", type=Path)
    parser.add_argument("--package-root", default="build/package", type=Path)
    args = parser.parse_args()

    source = Path(__file__).resolve().parent.parent
    build_root = (source / args.build_root).resolve()
    package_root = (source / args.package_root).resolve()
    (package_root / "stages").mkdir(parents=True, exist_ok=True)

    version_file = source / "VERSION"
    version = version_file.read_text(encoding="utf-8").strip()
    if not version.startswith("v"):
        raise SystemExit(f"VERSION must start with v: {version}")

    x86_build = build_root / "x86"
    x64_build = build_root / "x64"
    arm64_build = build_root / "arm64"
    arm64ec_build = build_root / "arm64ec"
    repro_dir = build_root / "arm64x_repro"

    stage_x86 = package_root / "stages" / "x86"
    stage_x64 = package_root / "stages" / "x64"
    stage_arm64 = package_root / "stages" / "arm64"
    stage_arm64x = package_root / "stages" / "arm64x"
    unified_stage = package_root / "unified_stage"

    configure(source, x86_build, args.generator, "Win32", version, [
        f"-DPINYINIME_ARCH_STAGE={stage_x86}",
        f"-DPINYINIME_UNIFIED_STAGE={unified_stage}",
        f"-DPINYINIME_SETUP_OUTPUT_DIR={package_root}",
    ])
    build(x86_build, args.config, "stage_package")

    configure(source, x64_build, args.generator, "x64", version, [
        f"-DPINYINIME_ARCH_STAGE={stage_x64}",
    ])
    build(x64_build, args.config, "stage_package")

    configure(source, arm64_build, args.generator, "ARM64", version, [
        f"-DPINYINIME_ARM64X_REPRO_DIR={repro_dir}",
        f"-DPINYINIME_ARCH_STAGE={stage_arm64}",
    ])
    build(arm64_build, args.config, "stage_package")

    configure(source, arm64ec_build, args.generator, "ARM64EC", version, [
        f"-DPINYINIME_ARM64X_REPRO_DIR={repro_dir}",
        "-DPINYINIME_ARM64X_ROLE=ARM64EC",
        f"-DPINYINIME_ARCH_STAGE={stage_arm64x}",
    ])
    build(arm64ec_build, args.config, "stage_package")

    run([
        python_path(), str(source / "tools" / "merge_payload_stages.py"),
        "--output", str(unified_stage),
        "--stage", str(stage_x86),
        "--stage", str(stage_x64),
        "--stage", str(stage_arm64),
        "--stage", str(stage_arm64x),
    ])

    build(x86_build, args.config, "package_installer")
    setup = package_root / f"PinyinIME-Setup-{version}.exe"
    if not setup.is_file():
        raise SystemExit(f"setup was not produced: {setup}")
    print(f"Unified setup: {setup}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
