"""Numeric LOAD fixtures from Fix8 CI; no firmware or device required."""
import contextlib
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

from scripts import check_memory_budget as budget

FLASH = budget.FLASH_BASE
RAM = budget.RAM_BASE
LIMIT = 188416


def elf(segments):
    header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01", 2, 40, 1, FLASH+1,
                         52, 0, 0, 52, 32, len(segments), 0, 0, 0)
    entries = b""
    offset = 4096
    for addr, size, memory in segments:
        entries += struct.pack("<8I", 1, offset, addr, addr, size, memory, 5, 1)
        offset += size
    return (header+entries).ljust(offset, b"\0")


class Budget(unittest.TestCase):
    def check(self, segments, bss=72544):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"test.elf"
            path.write_bytes(elf(segments))
            sections = {
                ".text": dict(size=segments[0][1], vma=FLASH, lma=FLASH),
                ".data": dict(size=396, vma=RAM, lma=FLASH+segments[0][1]),
                ".bss": dict(size=bss, vma=RAM+400, lma=FLASH+segments[0][1]+396),
                "._user_heap_stack": dict(size=1536, vma=RAM+400+bss, lma=FLASH+segments[0][1]+396),
            }
            output = io.StringIO()
            with patch.object(budget, "load_sections", return_value=sections), \
                    patch.object(sys, "argv", ["check", "--keyboard", "mochiko40he", "--elf", str(path)]), \
                    contextlib.redirect_stdout(output), contextlib.redirect_stderr(output):
                rc = budget.main()
            return rc, output.getvalue()

    def test_ci_layout(self):
        for first, bss, expected in [(130776, 72544, 57244), (132216, 73376, 55804)]:
            with self.subTest(first=first):
                end = FLASH+first+396
                rc, log = self.check([(FLASH, first, first), (FLASH+first, 396, 396),
                                      (end, 0, bss), (end, 0, 1536)], bss)
                self.assertEqual(rc, 0, log)
                self.assertIn(f"flash_used={first+396}/{LIMIT} headroom={expected}", log)
                self.assertIn(f"ram_used={bss+396}/102908 headroom={102908-bss-396} reserved_heap_stack=1536", log)

    def test_limits(self):
        for delta, ok in [(0, True), (1, False), (32768, False)]:
            n = LIMIT - 32768 + delta
            rc, log = self.check([(FLASH, n, n)])
            self.assertEqual(rc == 0, ok, log)
            self.assertIn(f"headroom={LIMIT-n}", log)
        for segments in ([(FLASH, LIMIT+1, LIMIT+1)], [(FLASH, 8, 8), (FLASH+LIMIT, 1, 1)],
                         [(FLASH-1, 8, 8)], [(RAM, 4, 4)], [(FLASH, 0, 1024)],
                         [(FLASH, 3, 2)]):
            self.assertEqual(self.check(segments)[0], 1)

    def test_gap_and_ram(self):
        rc, log = self.check([(FLASH, 300, 300), (FLASH+2000, 396, 396),
                              (FLASH+2396, 0, 50000)])
        self.assertEqual(rc, 0)
        self.assertIn("flash_used=2396/", log)
        for short in [0, 1]:
            rc, log = self.check([(FLASH, 400, 400)], 102908 - 16384 - 396 + short)
            self.assertEqual(rc, short, log)
            if short:
                self.assertIn("RAM headroom", log)

    def test_other_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"other.elf"
            path.write_bytes(elf([(FLASH+1024, 400000, 401000), (FLASH+401024, 0, 9000)]))
            self.assertEqual(budget.flash_usage(path, 512*1024), 401024)

    def test_corrupt(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/"broken.elf"
            for blob in (b"", bytes(100), elf([]), elf([(FLASH, 10, 10)])[:-1]):
                path.write_bytes(blob)
                with self.assertRaises((ValueError, struct.error)):
                    budget.flash_usage(path, LIMIT)
            with patch.object(budget.subprocess, "check_output", return_value=""):
                with self.assertRaises(ValueError):
                    budget.load_sections(str(path))
            with patch.object(budget.subprocess, "check_output", side_effect=OSError):
                with self.assertRaises(OSError):
                    budget.load_sections(str(path))
