#!/usr/bin/env python3

import json
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any

SCRIPT_PATH = Path(__file__).resolve().with_name("cppcheck_prepare.py")

PREDEFINED_DEFINES = (
    "-D__GNUC__=13",
    "-D__GNUC_MINOR__=2",
    "-D__GNUC_PATCHLEVEL__=0",
    "-D__arm__=1",
    "-D__thumb__=1",
)


class CppcheckPrepareTest(unittest.TestCase):
    def setUp(self) -> None:
        self._temporary_directory = tempfile.TemporaryDirectory()
        self.addCleanup(self._temporary_directory.cleanup)
        self.root = Path(self._temporary_directory.name)
        self.input_path = self.root / "compile_commands.json"
        self.output_path = self.root / "compile_commands.cppcheck.json"
        self.header_dir = self.root / ".cppcheck-defines"

    def write_entries(self, entries: Any) -> None:
        self.input_path.write_text(json.dumps(entries), encoding="utf-8")

    def run_prepare(
        self,
        entries: Any = None,
        extra_args: tuple[str, ...] = (),
    ) -> subprocess.CompletedProcess[str]:
        if entries is not None:
            self.write_entries(entries)
        return subprocess.run(
            [
                sys.executable,
                str(SCRIPT_PATH),
                "--input",
                "compile_commands.json",
                "--output",
                "compile_commands.cppcheck.json",
                "--header-dir",
                ".cppcheck-defines",
                *extra_args,
            ],
            cwd=self.root,
            text=True,
            capture_output=True,
            check=False,
        )

    def load_output(self) -> list[dict[str, Any]]:
        return json.loads(self.output_path.read_text(encoding="utf-8"))

    def entry_argv(self, entry: dict[str, Any]) -> list[str]:
        if "arguments" in entry:
            self.assertIsInstance(entry["arguments"], list)
            return entry["arguments"]
        return shlex.split(entry["command"], posix=True)

    def defs_headers(self) -> list[Path]:
        return sorted(self.header_dir.glob("defs-*.h"))

    def find_define_line(self, macro: str) -> str:
        prefix = f"#define {macro} "
        for header in self.defs_headers():
            for line in header.read_text(encoding="utf-8").splitlines():
                if line.startswith(prefix):
                    return line
        self.fail(f"definition for {macro} was not found in generated headers")

    def summary_line(self, result: subprocess.CompletedProcess[str]) -> str:
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip().splitlines()[-1]

    def include_paths(self, argv: list[str]) -> tuple[str, str]:
        include_indexes = [
            index for index, token in enumerate(argv) if token == "-include"
        ]
        self.assertEqual(len(include_indexes), 2)
        shim_path = argv[include_indexes[0] + 1]
        defs_path = argv[include_indexes[1] + 1]
        self.assertEqual(include_indexes[0] + 1, include_indexes[1] - 1)
        return shim_path, defs_path

    def test_command_string_space_manufacturer_is_extracted(self) -> None:
        entry = {
            "directory": "/work/libhmk",
            "file": "src/main.c",
            "output": "main.o",
            "command": (
                "arm-none-eabi-gcc -Os "
                '"-DUSB_MANUFACTURER_NAME=\\"Lady Tortie\\"" '
                '"-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}" '
                "-c src/main.c"
            ),
        }

        result = self.run_prepare([entry])

        self.assertEqual(
            self.summary_line(result),
            "entries=1 files=1 string_defines_extracted=1 headers=1",
        )
        output_text = self.output_path.read_text(encoding="utf-8")
        self.assertTrue(output_text.startswith("[\n {\n"))
        output = self.load_output()
        self.assertEqual(len(output), 1)
        self.assertEqual(output[0]["directory"], entry["directory"])
        self.assertEqual(output[0]["file"], entry["file"])
        self.assertEqual(output[0]["output"], entry["output"])
        self.assertNotIn("USB_MANUFACTURER_NAME", output[0]["command"])

        argv = self.entry_argv(output[0])
        self.assertFalse(
            any("USB_MANUFACTURER_NAME" in token for token in argv), argv
        )
        self.assertIn("-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}", argv)
        self.assertEqual(
            self.find_define_line("USB_MANUFACTURER_NAME"),
            '#define USB_MANUFACTURER_NAME "Lady Tortie"',
        )

        shim_path, defs_path = self.include_paths(argv)
        self.assertEqual(shim_path, ".cppcheck-defines/cppcheck_shim.h")
        self.assertEqual(
            defs_path, f".cppcheck-defines/{self.defs_headers()[0].name}"
        )
        self.assertEqual(
            argv[-4:],
            ["-include", shim_path, "-include", defs_path],
        )
        for macro in PREDEFINED_DEFINES:
            self.assertIn(macro, argv)

        shim_text = (self.root / shim_path).read_text(encoding="utf-8")
        self.assertIn("#ifndef __has_attribute", shim_text)
        self.assertIn("#define __has_attribute(x) 0", shim_text)
        self.assertIn("#ifndef __has_feature", shim_text)
        self.assertIn("#define __has_feature(x) 0", shim_text)

    def test_arguments_split_define_is_extracted_and_stays_list(self) -> None:
        entry = {
            "directory": "/work/libhmk",
            "file": "src/keyboard.c",
            "arguments": [
                "arm-none-eabi-gcc",
                "-Os",
                "-D",
                'USB_MANUFACTURER_NAME="Mochiko40HE Rev.2.2"',
                "-D",
                'USB_PRODUCT_NAME="Mochiko40HE"',
                "-c",
                "src/keyboard.c",
            ],
        }

        result = self.run_prepare([entry])

        self.assertEqual(
            self.summary_line(result),
            "entries=1 files=1 string_defines_extracted=2 headers=1",
        )
        output = self.load_output()
        self.assertIn("arguments", output[0])
        self.assertIsInstance(output[0]["arguments"], list)
        argv = output[0]["arguments"]
        self.assertEqual(argv[:4], ["arm-none-eabi-gcc", "-Os", "-c", "src/keyboard.c"])
        self.assertFalse(any("USB_MANUFACTURER_NAME" in token for token in argv))
        self.assertFalse(any("USB_PRODUCT_NAME" in token for token in argv))
        for macro in PREDEFINED_DEFINES:
            self.assertIn(macro, argv)

        header_text = self.defs_headers()[0].read_text(encoding="utf-8")
        manufacturer_line = (
            '#define USB_MANUFACTURER_NAME "Mochiko40HE Rev.2.2"'
        )
        product_line = '#define USB_PRODUCT_NAME "Mochiko40HE"'
        self.assertIn(manufacturer_line, header_text.splitlines())
        self.assertIn(product_line, header_text.splitlines())
        self.assertLess(
            header_text.index(manufacturer_line),
            header_text.index(product_line),
        )

    def test_transport_escaped_quotes_are_extracted(self) -> None:
        entry = {
            "file": "src/transport.c",
            "arguments": [
                "arm-none-eabi-gcc",
                '-DUSB_MANUFACTURER_NAME=\\"Lady Tortie\\"',
                "-c",
                "src/transport.c",
            ],
        }

        result = self.run_prepare([entry])

        self.assertEqual(
            self.summary_line(result),
            "entries=1 files=1 string_defines_extracted=1 headers=1",
        )
        argv = self.load_output()[0]["arguments"]
        self.assertFalse(any("USB_MANUFACTURER_NAME" in token for token in argv))
        self.assertEqual(
            self.find_define_line("USB_MANUFACTURER_NAME"),
            '#define USB_MANUFACTURER_NAME "Lady Tortie"',
        )

    def test_brace_list_and_numeric_defines_are_untouched(self) -> None:
        entry = {
            "file": "src/matrix.c",
            "command": (
                "arm-none-eabi-gcc -DNUM_KEYS=41 "
                '"-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}" '
                "-DDEBUG -c src/matrix.c"
            ),
        }

        result = self.run_prepare([entry])

        self.assertEqual(
            self.summary_line(result),
            "entries=1 files=1 string_defines_extracted=0 headers=1",
        )
        output = self.load_output()
        argv = self.entry_argv(output[0])
        self.assertIn("-DNUM_KEYS=41", argv)
        self.assertIn("-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}", argv)
        self.assertIn("-DDEBUG", argv)
        self.assertLess(
            argv.index("-DNUM_KEYS=41"),
            argv.index("-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}"),
        )
        self.assertLess(
            argv.index("-DADC_MUX_INPUT_MATRIX={{1, 2}, {3, 4}}"),
            argv.index("-DDEBUG"),
        )
        header_text = self.defs_headers()[0].read_text(encoding="utf-8")
        self.assertNotIn("#define NUM_KEYS", header_text)
        self.assertNotIn("#define ADC_MUX_INPUT_MATRIX", header_text)
        self.include_paths(argv)

    def test_entry_count_and_file_set_are_preserved(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": (
                    'arm-none-eabi-gcc "-DUSB_MANUFACTURER_NAME=\\"Lady Tortie\\"" '
                    "-c src/a.c"
                ),
            },
            {
                "file": "src/b.c",
                "arguments": [
                    "arm-none-eabi-gcc",
                    "-D",
                    'USB_MANUFACTURER_NAME="Lady Tortie"',
                    "-c",
                    "src/b.c",
                ],
            },
        ]

        result = self.run_prepare(entries)

        self.assertEqual(
            self.summary_line(result),
            "entries=2 files=2 string_defines_extracted=2 headers=1",
        )
        output = self.load_output()
        self.assertEqual(len(output), len(entries))
        self.assertEqual(
            {entry["file"] for entry in output},
            {entry["file"] for entry in entries},
        )
        self.assertEqual(output[0]["file"], "src/a.c")
        self.assertEqual(output[1]["file"], "src/b.c")

    def test_empty_database_fails(self) -> None:
        result = self.run_prepare([])

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("empty", result.stderr.lower())
        self.assertFalse(self.output_path.exists())

    def test_non_list_database_fails(self) -> None:
        result = self.run_prepare({"file": "src/a.c", "command": "gcc -c src/a.c"})

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("list", result.stderr.lower())
        self.assertFalse(self.output_path.exists())

    def test_invalid_entry_fails(self) -> None:
        for entry in (
            {"command": "gcc -c src/a.c"},
            {"file": "src/a.c"},
        ):
            with self.subTest(entry=entry):
                if self.output_path.exists():
                    self.output_path.unlink()
                result = self.run_prepare([entry])
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(result.stderr)
                self.assertFalse(self.output_path.exists())

    def test_require_define_passes_for_both_forms(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": "arm-none-eabi-gcc -DMOCHIKO_R22=1 -c src/a.c",
            },
            {
                "file": "src/b.c",
                "arguments": [
                    "arm-none-eabi-gcc",
                    "-D",
                    "MOCHIKO_R22=1",
                    "-c",
                    "src/b.c",
                ],
            },
        ]

        result = self.run_prepare(
            entries,
            ("--require-define", "MOCHIKO_R22=1"),
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("MOCHIKO_R22=1", result.stdout)
        self.assertIn("2 entries", result.stdout)
        self.assertEqual(
            result.stdout.strip().splitlines()[-1],
            "entries=2 files=2 string_defines_extracted=0 headers=1",
        )

    def test_require_define_fails_when_absent(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": "arm-none-eabi-gcc -DOTHER_KEY=1 -c src/a.c",
            }
        ]

        result = self.run_prepare(
            entries,
            ("--require-define", "MOCHIKO_R22=1"),
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("MOCHIKO_R22=1", result.stderr)
        self.assertFalse(self.output_path.exists())

    def test_conflicting_duplicate_define_fails(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": (
                    "arm-none-eabi-gcc "
                    '"-DUSB_MANUFACTURER_NAME=\\"One\\"" '
                    '"-DUSB_MANUFACTURER_NAME=\\"Two\\"" '
                    "-c src/a.c"
                ),
            }
        ]

        result = self.run_prepare(entries)

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("USB_MANUFACTURER_NAME", result.stderr)
        self.assertIn("conflicting", result.stderr.lower())
        self.assertFalse(self.output_path.exists())

    def test_identical_duplicate_string_define_is_deduplicated(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": (
                    "arm-none-eabi-gcc "
                    '"-DUSB_MANUFACTURER_NAME=\\"Same\\"" '
                    '"-DUSB_MANUFACTURER_NAME=\\"Same\\"" '
                    "-c src/a.c"
                ),
            }
        ]

        result = self.run_prepare(entries)

        self.assertEqual(
            self.summary_line(result),
            "entries=1 files=1 string_defines_extracted=2 headers=1",
        )
        header_text = self.defs_headers()[0].read_text(encoding="utf-8")
        self.assertEqual(
            header_text.count('#define USB_MANUFACTURER_NAME "Same"'),
            1,
        )

    def test_existing_predefined_macro_is_not_replaced(self) -> None:
        entries = [
            {
                "file": "src/a.c",
                "command": "arm-none-eabi-gcc -D__GNUC__=12 -c src/a.c",
            }
        ]

        result = self.run_prepare(entries)

        self.assertEqual(result.returncode, 0, result.stderr)
        argv = self.entry_argv(self.load_output()[0])
        self.assertIn("-D__GNUC__=12", argv)
        self.assertNotIn("-D__GNUC__=13", argv)
        self.assertIn("-D__GNUC_MINOR__=2", argv)
        self.assertIn("-D__arm__=1", argv)

    def test_escaped_quote_and_backslash_round_trip(self) -> None:
        c_literal_argument = r'-DGREETING="He said \"hi\" at C:\\temp"'
        transport_escaped_argument = (
            r'-DGREETING=\"He said \\\"hi\\\" at C:\\\\temp\"'
        )
        entries = [
            {
                "file": "src/message.c",
                "arguments": ["gcc", c_literal_argument, "-c", "src/message.c"],
            },
            {
                "file": "src/message_escaped.c",
                "arguments": [
                    "gcc",
                    transport_escaped_argument,
                    "-c",
                    "src/message_escaped.c",
                ],
            },
        ]

        result = self.run_prepare(entries)

        self.assertEqual(
            self.summary_line(result),
            "entries=2 files=2 string_defines_extracted=2 headers=1",
        )
        self.assertEqual(
            self.find_define_line("GREETING"),
            r'#define GREETING "He said \"hi\" at C:\\temp"',
        )

    def test_non_printable_characters_are_hex_escaped(self) -> None:
        entries = [
            {
                "file": "src/control.c",
                "arguments": [
                    "gcc",
                    r'-DCONTROL_VALUE="line\nnext"',
                    "-c",
                    "src/control.c",
                ],
            }
        ]

        result = self.run_prepare(entries)

        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(
            self.find_define_line("CONTROL_VALUE"),
            r'#define CONTROL_VALUE "line\x0Anext"',
        )

    @unittest.skipUnless(shutil.which("cppcheck"), "cppcheck is not installed")
    def test_cppcheck_reports_known_null_dereference(self) -> None:
        source = self.root / "a.c"
        source.write_text(
            "int main(void) {\n    int *value = 0;\n    return *value;\n}\n",
            encoding="utf-8",
        )
        cppcheck = shutil.which("cppcheck")
        self.assertIsNotNone(cppcheck)

        result = subprocess.run(
            [
                cppcheck,
                "--enable=warning",
                "--error-exitcode=1",
                str(source),
            ],
            cwd=self.root,
            text=True,
            capture_output=True,
            check=False,
        )

        self.assertNotEqual(result.returncode, 0)
        self.assertIn("a.c", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
