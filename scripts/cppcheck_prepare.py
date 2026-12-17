#!/usr/bin/env python3

import argparse
import hashlib
import json
import shlex
import sys
from collections import Counter
from pathlib import Path
from typing import Any

PREDEFINED_MACROS = (
    ("__GNUC__", "13"),
    ("__GNUC_MINOR__", "2"),
    ("__GNUC_PATCHLEVEL__", "0"),
    ("__arm__", "1"),
    ("__thumb__", "1"),
)

SHIM_HEADER_CONTENT = """#ifndef CPPCHECK_SHIM_H
#define CPPCHECK_SHIM_H

#ifndef __has_attribute
#define __has_attribute(x) 0
#endif

#ifndef __has_feature
#define __has_feature(x) 0
#endif

#endif
"""

SIMPLE_C_ESCAPES = {
    "a": "\a",
    "b": "\b",
    "f": "\f",
    "n": "\n",
    "r": "\r",
    "t": "\t",
    "v": "\v",
    "\\": "\\",
    '"': '"',
    "'": "'",
    "?": "?",
}
HEX_DIGITS = frozenset("0123456789abcdefABCDEF")
OCTAL_DIGITS = frozenset("01234567")


class PrepareError(Exception):
    pass


def _transport_unescape(value: str) -> str:
    result: list[str] = []
    index = 0
    while index < len(value):
        if value[index] == "\\" and index + 1 < len(value):
            result.append(value[index + 1])
            index += 2
        else:
            result.append(value[index])
            index += 1
    return "".join(result)


def _parse_c_string_literal(literal: str) -> str | None:
    if len(literal) < 2 or literal[0] != '"' or literal[-1] != '"':
        return None

    result: list[str] = []
    index = 1
    end = len(literal) - 1

    while index < end:
        char = literal[index]
        if char == '"':
            return None
        if char != "\\":
            result.append(char)
            index += 1
            continue

        if index + 1 >= end:
            return None

        escape = literal[index + 1]
        if escape in SIMPLE_C_ESCAPES:
            result.append(SIMPLE_C_ESCAPES[escape])
            index += 2
        elif escape == "x":
            digit_start = index + 2
            digit_end = digit_start
            while digit_end < end and literal[digit_end] in HEX_DIGITS:
                digit_end += 1
            if digit_end == digit_start:
                return None
            codepoint = int(literal[digit_start:digit_end], 16)
            if codepoint > 0x10FFFF:
                return None
            result.append(chr(codepoint))
            index = digit_end
        elif escape in OCTAL_DIGITS:
            digit_start = index + 1
            digit_end = digit_start
            while (
                digit_end < end
                and digit_end < digit_start + 3
                and literal[digit_end] in OCTAL_DIGITS
            ):
                digit_end += 1
            result.append(chr(int(literal[digit_start:digit_end], 8)))
            index = digit_end
        elif escape in ("u", "U"):
            digit_count = 4 if escape == "u" else 8
            digit_start = index + 2
            digit_end = digit_start + digit_count
            if digit_end > end:
                return None
            digits = literal[digit_start:digit_end]
            if any(digit not in HEX_DIGITS for digit in digits):
                return None
            codepoint = int(digits, 16)
            if codepoint > 0x10FFFF:
                return None
            result.append(chr(codepoint))
            index = digit_end
        else:
            result.append(escape)
            index += 2

    return "".join(result)


def _decode_string_define(raw_value: str) -> str | None:
    candidate = raw_value
    if len(candidate) >= 2 and candidate[0] == "'" and candidate[-1] == "'":
        candidate = candidate[1:-1]

    if candidate.startswith('\\"') and candidate.endswith('\\"'):
        candidate = _transport_unescape(candidate)

    if not candidate.startswith('"'):
        return None
    return _parse_c_string_literal(candidate)


def _split_define_assignment(assignment: str) -> tuple[str, str] | None:
    if "=" not in assignment:
        return None
    name, value = assignment.split("=", 1)
    if not name:
        return None
    return name, value


def _format_define_value(kind: str, value: str) -> str:
    if kind == "string":
        return repr(value)
    return value


def _record_define(
    seen: dict[str, tuple[str, str]],
    name: str,
    kind: str,
    value: str,
) -> None:
    current = (kind, value)
    previous = seen.get(name)
    if previous is not None and previous != current:
        raise PrepareError(
            f"conflicting definitions for {name}: "
            f"{_format_define_value(*previous)} vs "
            f"{_format_define_value(*current)}"
        )
    seen[name] = current


def _transform_argv(
    argv: list[str],
) -> tuple[list[str], dict[str, str], int]:
    transformed: list[str] = []
    seen: dict[str, tuple[str, str]] = {}
    extracted: dict[str, str] = {}
    extracted_count = 0
    index = 0

    while index < len(argv):
        token = argv[index]

        if token == "-D" and index + 1 < len(argv):
            assignment = argv[index + 1]
            parsed = _split_define_assignment(assignment)
            if parsed is not None:
                name, raw_value = parsed
                content = _decode_string_define(raw_value)
                if content is not None:
                    _record_define(seen, name, "string", content)
                    extracted[name] = content
                    extracted_count += 1
                    index += 2
                    continue
                _record_define(seen, name, "raw", raw_value)

            transformed.append(token)
            index += 1
            continue

        if token.startswith("-D") and len(token) > 2:
            parsed = _split_define_assignment(token[2:])
            if parsed is not None:
                name, raw_value = parsed
                content = _decode_string_define(raw_value)
                if content is not None:
                    _record_define(seen, name, "string", content)
                    extracted[name] = content
                    extracted_count += 1
                    index += 1
                    continue
                _record_define(seen, name, "raw", raw_value)

        transformed.append(token)
        index += 1

    return transformed, extracted, extracted_count


def _collect_defined_names(argv: list[str]) -> set[str]:
    names: set[str] = set()
    index = 0
    while index < len(argv):
        token = argv[index]
        assignment: str | None = None

        if token == "-D":
            if index + 1 < len(argv):
                assignment = argv[index + 1]
                index += 2
                if assignment:
                    name = assignment.split("=", 1)[0]
                    if name:
                        names.add(name)
                continue
        elif token.startswith("-D") and len(token) > 2:
            assignment = token[2:]
            if assignment:
                name = assignment.split("=", 1)[0]
                if name:
                    names.add(name)

        index += 1
    return names


def _argv_contains_define(argv: list[str], required: str) -> bool:
    joined = f"-D{required}"
    for index, token in enumerate(argv):
        if token == joined:
            return True
        if token == "-D" and index + 1 < len(argv) and argv[index + 1] == required:
            return True
    return False


def _escape_c_string(content: str) -> str:
    escaped: list[str] = []
    for char in content:
        codepoint = ord(char)
        if char == "\\":
            escaped.append("\\\\")
        elif char == '"':
            escaped.append('\\"')
        elif 0x20 <= codepoint <= 0x7E:
            escaped.append(char)
        elif codepoint <= 0xFF:
            escaped.append(f"\\x{codepoint:02X}")
        else:
            for byte in char.encode("utf-8"):
                escaped.append(f"\\x{byte:02X}")
    return "".join(escaped)


def _defines_fingerprint(defines: dict[str, str]) -> str:
    payload = json.dumps(
        sorted(defines.items()),
        ensure_ascii=False,
        separators=(",", ":"),
    ).encode("utf-8")
    return hashlib.sha1(payload).hexdigest()[:8]


def _write_defs_header(path: Path, digest: str, defines: dict[str, str]) -> None:
    guard = f"CPPCHECK_DEFS_{digest.upper()}"
    lines = [f"#ifndef {guard}", f"#define {guard}", ""]
    for name, content in sorted(defines.items()):
        lines.append(f'#define {name} "{_escape_c_string(content)}"')
    if defines:
        lines.append("")
    lines.extend(["#endif", ""])
    path.write_text("\n".join(lines), encoding="utf-8")


def _quote_command_argument(argument: str) -> str:
    if argument and not any(char.isspace() or char in '"\\' for char in argument):
        return argument
    escaped = argument.replace("\\", "\\\\").replace('"', '\\"')
    return f'"{escaped}"'


def _join_command_argv(argv: list[str]) -> str:
    return " ".join(_quote_command_argument(argument) for argument in argv)


def _entry_to_argv(entry: dict[str, Any], index: int) -> list[str]:
    if "arguments" in entry:
        arguments = entry["arguments"]
        if not isinstance(arguments, list) or not all(
            isinstance(argument, str) for argument in arguments
        ):
            raise PrepareError(
                f"entry {index} has invalid arguments (expected a list of strings)"
            )
        return list(arguments)

    command = entry.get("command")
    if not isinstance(command, str) or not command.strip():
        raise PrepareError(f"entry {index} is missing both command and arguments")
    try:
        return shlex.split(command, posix=True)
    except ValueError as exc:
        raise PrepareError(f"entry {index} has an invalid command: {exc}") from exc


def _load_database(input_path: Path) -> tuple[list[dict[str, Any]], list[list[str]]]:
    try:
        raw = input_path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as exc:
        raise PrepareError(f"failed to read {input_path}: {exc}") from exc

    try:
        data = json.loads(raw)
    except json.JSONDecodeError as exc:
        raise PrepareError(f"failed to parse {input_path}: {exc}") from exc

    if not isinstance(data, list):
        raise PrepareError("compile database must be a JSON list")
    if not data:
        raise PrepareError("compile database is empty")

    entries: list[dict[str, Any]] = []
    original_argvs: list[list[str]] = []
    for index, item in enumerate(data):
        if not isinstance(item, dict):
            raise PrepareError(f"entry {index} must be a JSON object")
        file_path = item.get("file")
        if not isinstance(file_path, str) or not file_path:
            raise PrepareError(f"entry {index} is missing file")
        if "command" not in item and "arguments" not in item:
            raise PrepareError(f"entry {index} is missing both command and arguments")
        entries.append(item)
        original_argvs.append(_entry_to_argv(item, index))

    return entries, original_argvs


def _append_analysis_arguments(
    argv: list[str],
    original_defined_names: set[str],
    shim_path: str,
    defs_path: str,
) -> list[str]:
    result = list(argv)
    for name, value in PREDEFINED_MACROS:
        if name not in original_defined_names:
            result.append(f"-D{name}={value}")
    result.extend(["-include", shim_path, "-include", defs_path])
    return result


def _verify_output_files(
    input_entries: list[dict[str, Any]],
    output_entries: list[dict[str, Any]],
) -> None:
    if len(output_entries) != len(input_entries):
        raise PrepareError("internal verification failed: entry count mismatch")

    input_files = Counter(entry["file"] for entry in input_entries)
    output_files = Counter(entry["file"] for entry in output_entries)
    if input_files != output_files:
        raise PrepareError("internal verification failed: file set mismatch")


def _validate_required_define(value: str) -> None:
    if "=" not in value or not value.split("=", 1)[0]:
        raise PrepareError(
            f"invalid --require-define value {value!r} (expected NAME=VALUE)"
        )


def prepare_database(
    input_path: Path,
    output_path: Path,
    header_dir: Path,
    required_define: str | None,
) -> tuple[int, int, int, int, int | None]:
    entries, original_argvs = _load_database(input_path)

    required_found: int | None = None
    if required_define is not None:
        _validate_required_define(required_define)
        required_found = sum(
            1
            for argv in original_argvs
            if _argv_contains_define(argv, required_define)
        )
        if required_found == 0:
            raise PrepareError(
                f"required define {required_define} was not found in any entry"
            )

    cleaned_argvs: list[list[str]] = []
    entry_defines: list[dict[str, str]] = []
    extracted_count = 0
    original_defined_names: list[set[str]] = []

    for original_argv in original_argvs:
        cleaned_argv, defines, count = _transform_argv(original_argv)
        cleaned_argvs.append(cleaned_argv)
        entry_defines.append(defines)
        extracted_count += count
        original_defined_names.append(_collect_defined_names(original_argv))

    groups: dict[tuple[tuple[str, str], ...], list[int]] = {}
    for index, defines in enumerate(entry_defines):
        key = tuple(sorted(defines.items()))
        groups.setdefault(key, []).append(index)

    header_dir.mkdir(parents=True, exist_ok=True)
    shim_path = header_dir / "cppcheck_shim.h"
    shim_path.write_text(SHIM_HEADER_CONTENT, encoding="utf-8")

    entry_defs_paths: dict[int, str] = {}
    used_header_paths: dict[str, tuple[tuple[str, str], ...]] = {}
    for key in groups:
        defines = dict(key)
        digest = _defines_fingerprint(defines)
        defs_path = header_dir / f"defs-{digest}.h"
        defs_path_string = str(defs_path)
        previous_key = used_header_paths.get(defs_path_string)
        if previous_key is not None and previous_key != key:
            raise PrepareError(f"SHA-1 prefix collision for {defs_path}")
        used_header_paths[defs_path_string] = key
        _write_defs_header(defs_path, digest, defines)
        for entry_index in groups[key]:
            entry_defs_paths[entry_index] = defs_path_string

    shim_path_string = str(shim_path)
    output_entries: list[dict[str, Any]] = []
    for index, entry in enumerate(entries):
        final_argv = _append_analysis_arguments(
            cleaned_argvs[index],
            original_defined_names[index],
            shim_path_string,
            entry_defs_paths[index],
        )
        output_entry = dict(entry)
        if "arguments" in entry:
            output_entry["arguments"] = final_argv
            if "command" in entry:
                output_entry["command"] = _join_command_argv(final_argv)
        else:
            output_entry["command"] = _join_command_argv(final_argv)
        output_entries.append(output_entry)

    _verify_output_files(entries, output_entries)

    output_path.parent.mkdir(parents=True, exist_ok=True)
    with output_path.open("w", encoding="utf-8") as handle:
        json.dump(output_entries, handle, indent=1)
        handle.write("\n")

    unique_files = len({entry["file"] for entry in entries})
    return (
        len(entries),
        unique_files,
        extracted_count,
        len(groups),
        required_found,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Prepare compile_commands.json for Cppcheck"
    )
    parser.add_argument("--input", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--header-dir", required=True, type=Path)
    parser.add_argument("--require-define")
    args = parser.parse_args(argv)

    try:
        entries, files, extracted, headers, required_found = prepare_database(
            args.input,
            args.output,
            args.header_dir,
            args.require_define,
        )
    except (PrepareError, OSError) as exc:
        print(f"cppcheck_prepare: error: {exc}", file=sys.stderr)
        return 1

    if args.require_define is not None:
        print(
            f"required define {args.require_define} found in "
            f"{required_found} entries"
        )
    print(
        f"entries={entries} files={files} "
        f"string_defines_extracted={extracted} headers={headers}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
