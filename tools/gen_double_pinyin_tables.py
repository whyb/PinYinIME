#!/usr/bin/env python3
"""Generate the static Rime double-pinyin -> full-pinyin syllable tables.

The source of truth is the `speller/algebra` section in each rime-ice schema.
Only the algebra operations needed by these schemas are implemented:
erase, derive, xform, and xlit. This script intentionally uses only the
Python standard library so regeneration does not add build dependencies.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys


SCHEMAS = (
    ("double_pinyin", "Natural"),
    ("double_pinyin_flypy", "Flypy"),
    ("double_pinyin_mspy", "Mspy"),
    ("double_pinyin_sogou", "Sogou"),
    ("double_pinyin_abc", "Abc"),
    ("double_pinyin_jiajia", "Jiajia"),
    ("double_pinyin_ziguang", "Ziguang"),
)


def _strip_yaml_comment(line: str) -> str:
    # The upstream rules do not contain '#' inside their regex/replacements.
    return line.split("#", 1)[0].rstrip()


def extract_algebra(schema_path: pathlib.Path) -> list[str]:
    lines = schema_path.read_text(encoding="utf-8").splitlines()
    in_speller = False
    algebra_indent: int | None = None
    rules: list[str] = []

    for raw_line in lines:
        if not raw_line.strip() or raw_line.lstrip().startswith("#"):
            continue
        indent = len(raw_line) - len(raw_line.lstrip(" "))
        text = _strip_yaml_comment(raw_line).strip()
        if not text:
            continue

        if not in_speller:
            if text == "speller:":
                in_speller = True
            continue

        if indent == 0:
            break
        if algebra_indent is None:
            if text == "algebra:" or text.startswith("algebra: "):
                algebra_indent = indent
            continue
        if indent <= algebra_indent:
            break
        if text.startswith("- "):
            rules.append(text[2:].strip())

    if not rules:
        raise ValueError(f"no speller/algebra rules found in {schema_path}")
    return rules


def split_algebra_rule(rule: str) -> tuple[str, list[str]]:
    parts = rule.split("/")
    if len(parts) < 2 or not parts[0]:
        raise ValueError(f"invalid algebra rule: {rule!r}")
    operation = parts[0]
    if operation not in {"erase", "derive", "xform", "xlit"}:
        raise ValueError(f"unsupported algebra operation: {rule!r}")
    if parts[-1] == "":
        parts = parts[:-1]
    return operation, parts[1:]


def expand_replacement(match: re.Match[str], template: str) -> str:
    out: list[str] = []
    index = 0
    while index < len(template):
        if template[index] == "$" and index + 1 < len(template):
            digit = template[index + 1]
            if "1" <= digit <= "9":
                group = int(digit)
                if match.re.groups and group <= match.re.groups:
                    out.append(match.group(group) or "")
                index += 2
                continue
        out.append(template[index])
        index += 1
    return "".join(out)


def apply_algebra(syllable: str, rules: list[str]) -> list[str]:
    spellings = {syllable}

    for rule in rules:
        operation, arguments = split_algebra_rule(rule)
        if operation == "erase":
            if len(arguments) != 1:
                raise ValueError(f"erase requires one argument: {rule!r}")
            pattern = re.compile(arguments[0])
            spellings = {value for value in spellings if not pattern.search(value)}
            continue

        if len(arguments) != 2:
            raise ValueError(f"{operation} requires two arguments: {rule!r}")
        source, replacement = arguments

        if operation == "xlit":
            if len(source) != len(replacement):
                raise ValueError(f"xlit arguments differ in length: {rule!r}")
            table = str.maketrans(source, replacement)
            spellings = {value.translate(table) for value in spellings}
            continue

        pattern = re.compile(source)
        if operation == "derive":
            derived = set(spellings)
            for value in spellings:
                if pattern.search(value):
                    derived.add(pattern.sub(lambda m: expand_replacement(m, replacement), value))
            spellings = derived
        else:  # xform
            transformed: set[str] = set()
            for value in spellings:
                if pattern.search(value):
                    transformed.add(pattern.sub(lambda m: expand_replacement(m, replacement), value))
                else:
                    transformed.add(value)
            spellings = transformed

    return sorted(value for value in spellings if value)


def load_valid_syllables(engine_header: pathlib.Path) -> list[str]:
    text = engine_header.read_text(encoding="utf-8")
    marker = "const char* raw[]"
    start = text.find(marker)
    if start < 0:
        raise ValueError(f"{engine_header}: validSyllables raw array not found")
    start = text.find("{", start)
    end = text.find("};", start)
    if start < 0 or end < 0:
        raise ValueError(f"{engine_header}: malformed validSyllables raw array")
    syllables = re.findall(r'"([a-z]+)"', text[start:end])
    if not syllables:
        raise ValueError(f"{engine_header}: no syllables found")
    return syllables


def source_commit(rime_ice: pathlib.Path, override: str | None) -> str:
    if override:
        return override
    try:
        return subprocess.check_output(
            ["git", "-C", str(rime_ice), "rev-parse", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
    except (OSError, subprocess.CalledProcessError) as exc:
        raise RuntimeError("cannot determine rime-ice commit; pass --commit") from exc


def cpp_literal(value: str) -> str:
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def build_tables(
    rime_ice: pathlib.Path,
    engine_header: pathlib.Path,
) -> tuple[list[str], list[list[tuple[str, str]]]]:
    syllables = load_valid_syllables(engine_header)
    tables: list[list[tuple[str, str]]] = []

    for schema_id, _ in SCHEMAS:
        schema_path = rime_ice / f"{schema_id}.schema.yaml"
        rules = extract_algebra(schema_path)
        entries: set[tuple[str, str]] = set()
        covered: set[str] = set()
        for syllable in syllables:
            for code in apply_algebra(syllable, rules):
                if not re.fullmatch(r"[a-z;]+", code):
                    raise ValueError(
                        f"{schema_id}: generated invalid code {code!r} for {syllable!r}"
                    )
                entries.add((code, syllable))
                covered.add(syllable)

        missing = sorted(set(syllables) - covered)
        if missing:
            raise ValueError(f"{schema_id}: syllables without a code: {missing}")
        tables.append(sorted(entries))

    return syllables, tables


def render_header(
    syllables: list[str],
    tables: list[list[tuple[str, str]]],
    commit: str,
    command: str,
) -> str:
    lines = [
        "// Generated by tools/gen_double_pinyin_tables.py. DO NOT EDIT.",
        f"// rime-ice commit: {commit}",
        f"// Generation command: {command}",
        f"// Syllable source: dll/pinyin_engine.h validSyllables() ({len(syllables)} syllables)",
        "",
        "#pragma once",
        "",
        "#include <cstddef>",
        "",
        "namespace double_pinyin_generated {",
        "",
        "struct Entry {",
        "    const char* code;",
        "    const char* syllable;",
        "};",
        "",
        "struct SchemeTable {",
        "    const Entry* entries;",
        "    std::size_t count;",
        "};",
        "",
    ]

    for (_, enum_name), entries in zip(SCHEMAS, tables):
        lines.append(f"inline constexpr Entry k{enum_name}Entries[] = {{")
        for code, syllable in entries:
            lines.append(f"    {{{cpp_literal(code)}, {cpp_literal(syllable)}}},")
        lines.append("};")
        lines.append("")

    lines.append("inline constexpr SchemeTable kSchemeTables[] = {")
    for (_, enum_name), entries in zip(SCHEMAS, tables):
        lines.append(f"    {{k{enum_name}Entries, {len(entries)}}},")
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace double_pinyin_generated")
    lines.append("")
    return "\n".join(lines)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--rime-ice", type=pathlib.Path, default=pathlib.Path("rime-ice"))
    parser.add_argument(
        "--pinyin-engine",
        type=pathlib.Path,
        default=pathlib.Path("dll/pinyin_engine.h"),
    )
    parser.add_argument(
        "--output",
        type=pathlib.Path,
        default=pathlib.Path("shared/double_pinyin_tables_generated.h"),
    )
    parser.add_argument("--commit", help="override the rime-ice commit recorded in the header")
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    syllables, tables = build_tables(args.rime_ice, args.pinyin_engine)
    commit = source_commit(args.rime_ice, args.commit)
    command = (
        "python tools/gen_double_pinyin_tables.py "
        "--rime-ice rime-ice --pinyin-engine dll/pinyin_engine.h "
        "--output shared/double_pinyin_tables_generated.h"
    )
    args.output.write_text(
        render_header(syllables, tables, commit, command),
        encoding="utf-8",
        newline="\n",
    )
    print(f"rime-ice commit: {commit}")
    print(f"syllables: {len(syllables)}")
    for (schema_id, _), entries in zip(SCHEMAS, tables):
        print(f"{schema_id}: {len(entries)} entries")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Exception as exc:  # keep regeneration failures concise
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)