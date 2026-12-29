"""Fix2 offline tests. All device and process responses are synthetic or replayed."""
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from scripts import test_autotest_a1_fix1 as previous
from scripts.autotest import build, common, device, dfu


class Session(unittest.TestCase):
    def attempt(self, change=0, log=previous.LEAVE, same=False, record=None, paired=False, size=131172):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.hw = previous.Offline(self)
        if size != 131172:
            self.hw.length = size
            self.hw.data = previous.base.firmware(size)
            self.hw.case = "variant"
        if same:
            self.hw.old = self.hw.data
        self.writes = []
        self.number = 22
        self.listings = 0

        if paired:
            def check(mode):
                self.assertEqual(mode, self.hw.mode)
                if mode == device.NORMAL:
                    return 1, 23 if self.listings else 21
                return 1, 23 if change > 1 and len(self.hw.transfers()) >= change-1 else 22
            self.enterContext(patch.object(device, "check", check))

        def run(*args, **kwargs):
            rc, text = self.hw(*args, **kwargs)
            if args[-1] == "-l":
                self.listings += 1
                if change and self.listings >= change:
                    self.number = 23
                text = text.replace("devnum=22", f"devnum={self.number}")
            return rc, log if rc == 74 else text

        return dfu.deliver(self.folder, run, self.hw.data, self.hw.old, "on" if size != 131172 else "off",
                           record or (lambda: self.writes.append(True)))

    def test_reenumeration(self):
        with self.assertRaisesRegex(common.Stop, "DFU_SESSION_CHANGED"):
            self.attempt(change=2)
        self.assertEqual(self.hw.transfers(), ["-U"])
        self.assertEqual(self.writes, [])

    def test_progress(self):
        for end in ("100% 1 bytes", "22% 131172 bytes"):
            with self.subTest(end=end), self.assertRaisesRegex(common.Stop, "TRANSFER"):
                self.attempt(log=previous.LEAVE.replace("100%       131172 bytes", end))


    def test_target_and_budget(self):
        for change, same, history, writes in [
                (1, False, [], 0), (2, False, ["-U"], 0),
                (3, False, ["-U", "-D"], 1), (4, False, ["-U", "-D", "-U"], 1),
                (2, True, ["-U"], 0), (3, True, ["-U", "-U"], 0)]:
            with self.subTest(change=change, same=same):
                with self.assertRaisesRegex(common.Stop, "DFU_SESSION_CHANGED"):
                    self.attempt(change=change, same=same, paired=True)
                self.assertEqual(self.hw.transfers(), history)
                self.assertEqual(len(self.writes), writes)
        with self.assertRaises(OSError):
            self.attempt(record=lambda: self.folder.read_bytes())
        self.assertEqual(self.hw.transfers(), ["-U"])

    def test_layout_identity(self):
        identity = dfu.layout(previous.LIST)
        self.assertEqual(identity, dfu.layout(previous.ZERO))
        for old, new in [("0200", "0300"), ("AT32", "other"), ("cfg=1", "cfg=2")]:
            self.assertNotEqual(identity, dfu.layout(previous.LIST.replace(old, new)))
        with patch.object(device, "check", side_effect=[(1, 22), (1, 23)]):
            with tempfile.TemporaryDirectory() as tmp:
                session = dfu.Session(Path(tmp), 131172)
                with self.assertRaisesRegex(common.Stop, "DFU_SESSION_CHANGED"):
                    session.confirm(lambda *args: (0, previous.LIST), [], "backup")

    def test_progress_variants(self):
        prefix, tail = previous.LEAVE.split("Upload  [")
        _, end = tail.split("\n", 1)
        for n in (131172, 132612):
            for progress, ok in [
                    ("", True),
                    (f"0% 0 bytes\rUpload [=] 22% 220 bytes\rUpload [=] 22% 220 bytes\n"
                     f"Upload [=] 100% {n} bytes", True),
                    (f"100% {n} bytes", True), ("100% 1 bytes", False),
                    (f"22% {n} bytes", False), (f"101% {n} bytes", False),
                    (f"100% {n+1} bytes", False), ("bad", False),
                    (f"30% 20 bytes\rUpload [=] 31% 19 bytes\rUpload [=] 100% {n} bytes", False),
                    (f"30% 20 bytes\rUpload [=] 29% 21 bytes\rUpload [=] 100% {n} bytes", False),
                    (f"100% 10 bytes\rUpload [=] 100% {n} bytes", False)]:
                with self.subTest(n=n, progress=progress):
                    log = prefix + ("Upload [=] "+progress+"\n" if progress else "") + end
                    self.assertEqual(dfu.known_leave(log, n), ok)
                    if ok:
                        self.assertEqual(self.attempt(log=log, size=n, paired=True)["delivery"], "PASS_WITH_WARNING")
                    else:
                        with self.assertRaisesRegex(common.Stop, "TRANSFER"):
                            self.attempt(log=log, size=n)
                    self.assertEqual(self.hw.transfers(), ["-U", "-D", "-U", "-U"])
                    audit = previous.cli.load(self.folder/"leave.progress.json")
                    self.assertEqual((audit["rc"], audit["requested"]), (74, n))
                    if not progress:
                        self.assertIsNone(audit["progress"])
        for log in (previous.LEAVE.replace("status(0)", "status(3)"), "Error\n"+previous.LEAVE):
            self.assertFalse(dfu.known_leave(log, 131172))
            with self.assertRaisesRegex(common.Stop, "TRANSFER"):
                self.attempt(log=log)


class Inputs(previous.CommandCase):
    def changed(self, name, ignored=False):
        file = self.repo / name
        file.parent.mkdir(parents=True, exist_ok=True)
        if ignored:
            (self.repo/".git/info/exclude").write_text(name+"\n")
            self.src.write_text('#include "../include/local.h"\nint x = VALUE;\n')
        file.write_text("#define VALUE 1\n" if ignored else "int y = 1;\n")
        if ignored:
            with self.stream.open("a") as stream:
                stream.write(f'# 1 "{name}" 1\n')
        else:
            obj = self.stream.parent/"venv/new.o"
            obj.parent.mkdir()
            obj.touch()
            obj.with_suffix(".i").write_text(f'# 1 "{name}"\n')
        self.manifest["compiled"] = build.compiled("off")
        self.assertIn(name, self.manifest["compiled"]["dependencies"])
        self.manifest["source"] = build.source(self.runner)
        self.write_manifest()
        plan = self.plan()
        file.write_text(file.read_text().replace("1", "2"))
        self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")

    def test_ignored_header(self):
        self.changed("include/local.h", True)

    def test_nested_venv(self):
        self.changed("src/venv/new.c")

    def test_live_inputs(self):
        plan = self.plan()
        for name in (*build._GENERATED, build._LINKER, "src/new.c"):
            path = self.repo/name
            old = path.read_bytes()
            with self.subTest(name=name):
                path.write_bytes(b"changed")
                self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")
                path.write_bytes(old)
                renamed = path.rename(self.repo/"elsewhere")
                self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")
                path.symlink_to(renamed)
                self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")
                path.unlink()
                renamed.rename(path)
        with self.stream.open("a") as f:
            f.write('# malformed\n')
        self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")

    def test_new_source_and_log(self):
        log = self.repo/"src/results.log"
        log.write_text("a")
        self.manifest["source"] = build.source(self.runner)
        self.write_manifest()
        plan = self.plan()
        log.write_text("b")
        self.blocked(plan, (), 0)
        (self.repo/".git/info/exclude").write_text("src/*.c\n")
        self.manifest["source"] = build.source(self.runner)
        self.write_manifest()
        plan = self.plan()
        (self.repo/"src/次 回.c").write_text("int y;")
        self.blocked(plan, previous.FLAGS, 3, "SOURCE_CHANGED")

    def test_budget_guard(self):
        self.manifest["checks"]["check_memory_budget"] = 1
        self.write_manifest()
        result = self.command(0, "plan", "--variant", "off", "--recovery", self.recovery)
        self.assertEqual(result["plan"]["blocked"], ["BUILD_CHECK_FAILED"])
        self.blocked(result["plan_id"], previous.FLAGS, 3, "EXECUTION_BLOCKED")
        self.manifest["checks"]["check_memory_budget"] = 0
        self.write_manifest()
        result = self.command(0, "plan", "--variant", "off")
        self.assertEqual(result["plan"]["blocked"], ["RECOVERY_REQUIRED"])
        del self.manifest["compiled"]
        self.write_manifest()
        self.assertEqual(self.command(3, "plan", "--variant", "off")["reason_code"], "SOURCE_CHANGED")
