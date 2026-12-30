"""Offline replay of user-supplied excerpts with synthetic firmware and responses."""
import contextlib
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from scripts import test_autotest_a1 as base
from scripts.generate_metadata import ms_os_20_guid_def
from scripts.autotest import __main__ as cli, build, common, device, dfu, measure

FIX = Path(__file__).parent / "fixtures/autotest_a1"
LIST = (FIX / "dfu-list-direct.txt").read_text()
LEAVE = (FIX / "leave-off-74.txt").read_text()
ONE, ZERO = LIST.splitlines()
FLAGS = ("--execute", "--allow-flash")
BAD = [("--ex", "--al"), ("--exec", "--allow-flash"),
       ("--execute", "--allow-f"), ("--allow-flash=true",)]


class Replay(unittest.TestCase):
    def test_layout(self):
        for text in (LIST, ZERO, base.ROW, ZERO+"\r\n"+ONE, LIST.replace("AT32", "a, b")):
            with self.subTest(text=text):
                dfu.layout(text)

    def test_leave(self):
        self.assertTrue(dfu.known_leave(LEAVE, 131172))

    def test_flags(self):
        for args in BAD:
            with self.subTest(args=args), patch.object(sys, "argv", [
                    "cli", "run", "--session", "dummy", "--plan-id", "id", *args]):
                with self.assertRaises(common.Stop) as error:
                    cli.parse()
                self.assertEqual(error.exception.code, 2)


class RepoCase(unittest.TestCase):
    def setUp(self):
        tmp = self.enterContext(tempfile.TemporaryDirectory())
        self.root = Path(tmp)
        self.repo = self.root / "repo"
        self.repo.mkdir()
        (self.repo/"setup.py").touch()
        for args in (["init", "-q"], ["-c", "user.name=Test", "-c", "user.email=a@example.org",
                                     "commit", "-qm", "base", "--allow-empty"]):
            subprocess.run(["git", *args], cwd=self.repo, check=True, timeout=10)
        for module in (common, build, cli):
            self.enterContext(patch.object(module, "ROOT", self.repo))
        self.src = self.repo / "src/new.c"
        self.src.parent.mkdir()
        self.src.write_text("int x = 1;")
        self.runner = common.Runner(self.root)


class Source(RepoCase):
    def test_same_length(self):
        before = build.source(self.runner)
        self.src.write_text("int x = 2;")
        self.assertNotEqual(before, build.source(self.runner))

    def test_names_and_scope(self):
        log = self.repo / "src/local.log"
        log.write_text("a")
        before = build.source(self.runner)
        log.write_text("b")
        self.assertEqual(before, build.source(self.runner))
        header = self.repo / "src/空 白\n.h"
        header.write_bytes(b"data")
        added = build.source(self.runner)
        self.assertEqual(added["inputs"]["src/空 白\n.h"], common.digest(b"data"))
        self.assertEqual(added, build.source(self.runner))
        header = header.rename(self.repo / "src/空 白\r.h")
        self.assertNotEqual(added, build.source(self.runner))
        header.unlink()
        self.assertEqual(before, build.source(self.runner))
        header.symlink_to(log.parent.parent.parent / "outside")
        header.resolve().write_bytes(b"private")
        with self.assertRaisesRegex(common.Stop, "SOURCE_CHANGED"):
            build.source(self.runner)

    def test_scope_and_missing(self):
        for name in ("scripts/tool.py", "hardware/at32/new.S", "linker/new.ld",
                     "keyboards/mochiko40he/keyboard.json", "include/new.h"):
            path = self.repo / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"input")
            self.assertIn(name, build.source(self.runner)["inputs"])
        for raw in (b"src/lost.c\0", b"src/unknown.xyz\0", b"src/new.c"):
            with self.assertRaisesRegex(common.Stop, "SOURCE_CHANGED"):
                build.untracked_inputs(raw)


class Negative(unittest.TestCase):
    def test_bad_layout(self):
        cases = [ONE, LIST+"\n"+ZERO, LIST.replace("devnum=22", "devnum=8", 1),
                 LIST.replace("2e3c", "1234", 1), ONE.replace("alt=1", "alt=0"),
                 ZERO.replace("intf=0, ", ""), ZERO.replace("intf", "intf=0, intf"),
                 ZERO.replace("intf=0", "intf=1"), ZERO.replace("path=", "\npath="),
                 ZERO[:-1], ZERO.replace("1-4", "1-40"), ZERO.replace("0800", "0801"),
                 ZERO.replace("128", "127"), ZERO.replace("002", "004"), ZERO.replace("Kg", "Ka")]
        with patch.object(device, "check", return_value=(1, 22)):
            for text in cases:
                with self.subTest(text=text):
                    calls = []

                    def run(*args, **kwargs):
                        calls.append(args)
                        return 0, text

                    with self.assertRaisesRegex(common.Stop, "FLASH_LAYOUT"):
                        with tempfile.TemporaryDirectory() as tmp:
                            dfu.transfer(run, "0x08000000:188416", "-U", "backup",
                                         session=dfu.Session(Path(tmp), 131172))
                    self.assertEqual([a[-1] for a in calls], ["-l"])

    def test_leave_lines(self):
        banner = "dfu-util 0.11\n\n"
        progress = LEAVE.replace("Upload  ", "Upload  [   ]  0%  0 bytes\rUpload  ")
        self.assertTrue(dfu.known_leave(banner + progress.replace("\n", "\r\n")+"\n", 131172))
        lines = LEAVE.splitlines()
        for i in range(-3, 0):
            self.assertFalse(dfu.known_leave(LEAVE.replace(lines[i], ""), 131172))
            self.assertFalse(dfu.known_leave(LEAVE.replace(lines[i], (lines[i]+"\n")*2), 131172))
        for extra in ("No error", "Warning", "timeout", "dfu-util: Error", "unknown"):
            self.assertFalse(dfu.known_leave(extra+"\n"+LEAVE, 131172))
        self.assertFalse(dfu.known_leave(LEAVE.replace("status(0)", "status(1)"), 131172))
        self.assertFalse(dfu.known_leave(LEAVE.replace("dfuIDLE", "dfuERROR"), 131172))
        self.assertFalse(dfu.known_leave("\n".join(lines[:-3]+lines[-3:][::-1]), 131172))

    def test_leave_request_required(self):
        def run(*args, **kwargs):
            return (0, LIST) if args[-1] == "-l" else (74, LEAVE)

        with patch.object(device, "check", return_value=(1, 22)):
            for address, leave in (("0x08000000:131172", True),
                                   ("0x08000000:131172:leave", False)):
                with self.assertRaisesRegex(common.Stop, "TRANSFER"):
                    with tempfile.TemporaryDirectory() as tmp:
                        dfu.transfer(run, address, "-U", "verify", leave,
                                     session=dfu.Session(Path(tmp), 131172))


class Offline:
    """Synthetic ON backup, OFF target, and simulated sysfs/child processes."""
    def __init__(self, test):
        self.test = test
        self.calls = []
        self.length = 131172
        self.data = base.firmware()
        self.old = base.firmware(132612, b'o')
        self.case = ""
        self.mode = device.NORMAL
        self.clock = 0
        self.waits = []
        test.enterContext(patch.object(device, "inventory", self.inventory))
        test.enterContext(patch.object(device, "check", self.check))
        # Only simulated device operations may advance this clock. In particular,
        # subprocess polling must use the real time module.
        test.enterContext(patch.object(device, "time", self))
        test.enterContext(patch.object(measure, "time", self))

    def monotonic(self):
        return self.clock

    def inventory(self):
        return {m: [device.PORT] if m == self.mode else [] for m in (device.NORMAL, device.DFU)}

    def check(self, mode):
        self.test.assertEqual(mode, self.mode)
        return (1, 22)

    def sleep(self, seconds):
        self.clock += seconds
        self.waits.append(seconds)

    def __call__(self, *args, **kwargs):
        self.calls.append(args)
        if args[0] == "dfu-suffix":
            return 0, ""
        if args[0] == sys.executable:
            if "--bootloader" in args:
                self.mode = device.DFU
            if args[-1] == "list" and self.case == "hid":
                return 1, ""
            if "--mux-dma" in args and self.case == "diagnostic":
                raise common.Stop("PROCESS_FAILED", 5)
            if "--fault-json" in args:
                args[-1].write_text('{"state":"VALID"}')
            if "--mux-dma" in args:
                return 0, "fallback_count : 1"
            if "--phase-json" in args:
                diag = {"info": {"version": 5 if self.case == "version" else 6},
                        "record": {"diag1_post_a2": {"enabled": self.case == "variant"}}}
                args[-1].write_text(json.dumps({"diag1": diag}))
            return 0, ""
        self.test.assertEqual(args[:7], ("dfu-util", "-d", device.DFU, "-p", "1-4", "-a", "0"))
        if args[-1] == "-l":
            if self.case == "moved" and sum(a[-1] == "-l" for a in self.calls) == 2:
                return 0, LIST.replace("1-4", "1-40")
            return 0, LIST
        address, flag, path = args[-3:]
        if flag == "-D":
            self.test.assertEqual(address, dfu.ADDRESS)
            self.test.assertEqual(path.read_bytes(), self.data)
            self.test.assertEqual(len(self.data), self.length + 16)
            return (74 if self.case == "write" else 0), LEAVE
        self.test.assertEqual(flag, "-U")
        if path.name == "backup.raw":
            self.test.assertEqual(address, "0x08000000:188416")
            path.write_bytes(self.old[:-16].ljust(188416, b'\xff'))
            return (74 if self.case == "backup" else 0), LEAVE
        leave = path.name == "leave.raw"
        self.test.assertEqual(address, f"0x08000000:{self.length}" + (":leave" if leave else ""))
        raw = self.data[:-16]
        if self.case == ("leave_diff" if leave else "verify_diff"):
            raw = raw[:-1] + b"!"
        if leave and self.case == "short":
            raw = raw[:-1]
        path.write_bytes(raw)
        if leave:
            self.mode = None if self.case == "timeout" else device.NORMAL
            return (0 if self.case == "same" else 74), LEAVE
        return (74 if self.case == "verify" else 0), LEAVE

    def transfers(self):
        return [a[-2] for a in self.calls if "-s" in a]


class Delivery(unittest.TestCase):
    def attempt(self, case):
        self.folder = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.hw = Offline(self)
        self.hw.case = case
        if case == "same":
            self.hw.old = self.hw.data
        self.writes = []
        return dfu.deliver(self.folder, self.hw, self.hw.data, self.hw.old, "off",
                           lambda: self.writes.append(True))

    def test_replay_off(self):
        self.assertEqual(self.attempt("off"), {"written": True, "delivery": "PASS_WITH_WARNING"})
        self.assertEqual(self.hw.transfers(), ["-U", "-D", "-U", "-U"])
        self.assertEqual(self.writes, [True])
        self.assertEqual(self.hw.waits, [30])
        self.assertEqual([a[3] for a in self.hw.calls if a[0] == sys.executable],
                         ["--bootloader", "list", "--mux-fault", "--mux-dma",
                          "--mux-fault", "--mux-phase"])
        self.assertEqual(cli.load(self.folder/"leave.raw.json")["rc"], 74)

    def test_same(self):
        self.assertEqual(self.attempt("same"), {"written": False, "delivery": "PASS"})
        self.assertEqual(self.writes, [])
        self.assertEqual(self.hw.transfers(), ["-U"]*3)

    def test_stop(self):
        for case, count in (("moved", 1), ("backup", 1), ("write", 2), ("verify", 3),
                            ("verify_diff", 3), ("short", 4), ("leave_diff", 4),
                            ("timeout", 4), ("hid", 4), ("diagnostic", 4),
                            ("version", 4), ("variant", 4)):
            with self.subTest(case=case):
                with self.assertRaises(common.Stop):
                    self.attempt(case)
                self.assertEqual(self.hw.transfers(), ["-U", "-D", "-U", "-U"][:count])


class CommandCase(RepoCase):
    def setUp(self):
        super().setUp()
        self.setup_session()

    def setup_session(self):
        self.hw = Offline(self)
        self.session = self.root / "session"
        self.recovery = self.root / "known.bin"
        self.recovery.write_bytes(self.hw.old)
        self.enterContext(patch.object(cli, "port_lock", lambda: tempfile.TemporaryFile()))
        self.delivery = self.enterContext(patch.object(dfu, "deliver", wraps=dfu.deliver))

        def runner(folder, code=5):
            real = common.Runner(folder)
            return lambda *a, **kw: (real if a[0] == "git" else self.hw)(*a, **kw)

        self.enterContext(patch.object(cli, "Runner", runner))
        self.command(0, "init", "--port", "1-4", "--max-writes", "1")
        self.trial = self.session / "trial-0001"
        self.trial.mkdir()
        common.save(self.trial/"variant.json", "off")
        (self.trial/"firmware.bin").write_bytes(self.hw.data)
        for name in (*build._GENERATED, build._LINKER):
            file = self.repo/name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text("generated")
        header = ms_os_20_guid_def(base.GUID)
        (self.repo/"include/metadata.h").write_text(header)
        (self.trial/"metadata.h").write_text(header)
        setup = build.generated(self.repo)
        common.save(self.trial/"guid.json", dict(requested=base.GUID, setup=base.GUID, generated=setup))
        obj = self.repo/".pio/build"/build.ENV/"src/new.o"
        obj.parent.mkdir(parents=True)
        obj.touch()
        self.stream = obj.with_suffix(".i")
        self.stream.write_text(''.join(f'# 1 "{name}"\n' for name in
                                       ("src/new.c", *build._GENERATED[1:])))
        self.manifest = dict(variant="off", compiled=build.compiled("off"), source=build.source(self.runner), checks={"test": 0},
                             guid_mode="explicit", ms_os_20_guid=base.GUID, guid_offset=60, setup_generated=setup,
                             files={name:build.input_digest(self.trial/name) for name in
                                    ("guid.json", "metadata.h", "firmware.bin")}, sha256=common.digest(self.hw.data),
                             body_sha256=common.digest(self.hw.data[:-16]))
        self.write_manifest()

    def write_manifest(self):
        (self.trial/"manifest.json").write_text(json.dumps(self.manifest))

    def command(self, code, name, *args):
        output = io.StringIO()
        argv = ["cli", name, "--json", "--session", str(self.session), *map(str, args)]
        with patch.object(sys, "argv", argv), contextlib.redirect_stdout(output):
            rc = cli.main()
        result = json.loads(output.getvalue())
        self.assertEqual(rc, code, result)
        self.assertEqual(result["command"], name)
        return result

    def plan(self, recovery=True):
        options = ("--recovery", self.recovery) if recovery else ()
        return self.command(0, "plan", "--variant", "off", *options)["plan_id"]

    def blocked(self, plan, flags, code, reason=None):
        result = self.command(code, "run", "--plan-id", plan, *flags)
        if reason:
            self.assertEqual(result["reason_code"], reason)
        if not code:
            self.assertEqual(result["status"], "DRY_RUN")
        self.delivery.assert_not_called()
        self.assertTrue(all(a[0] == "dfu-suffix" for a in self.hw.calls))
        self.assertFalse((self.trial/"write.json").exists())


class Command(CommandCase):
    def test_permissions(self):
        plan = self.plan()
        for flags in BAD:
            with self.subTest(flags=flags):
                self.blocked(plan, flags, 2)
        self.blocked(plan, (), 0)
        self.blocked(plan, FLAGS[1:], 0)
        self.blocked(plan, FLAGS[:1], 3, "EXECUTION_BLOCKED")
        result = self.command(0, "run", "--plan-id", plan, *FLAGS)
        self.assertEqual(result["delivery"], "PASS_WITH_WARNING")
        self.assertEqual(cli.load(self.trial/"write.json"), plan)

    def test_edit_after_plan(self):
        plan = self.plan()
        self.src.write_text("int x = 2;")
        self.blocked(plan, FLAGS, 3, "SOURCE_CHANGED")
        self.assertEqual(self.command(3, "plan", "--variant", "off")["reason_code"], "SOURCE_CHANGED")

    def test_old_manifest(self):
        del self.manifest["source"]["inputs"]
        self.write_manifest()
        self.assertEqual(self.command(3, "plan", "--variant", "off")["reason_code"], "SOURCE_CHANGED")

    def test_guards(self):
        self.blocked(self.plan(False), FLAGS, 3, "EXECUTION_BLOCKED")
        stale = self.plan()
        self.manifest["checks"]["test"] = 1
        self.write_manifest()
        self.blocked(stale, FLAGS, 3, "STALE_PLAN")
        self.blocked(self.plan(), FLAGS, 3, "EXECUTION_BLOCKED")
        self.manifest["checks"]["test"] = 0
        self.write_manifest()
        other = self.session/"trial-0000"
        other.mkdir()
        common.save(other/"variant.json", "on")
        common.save(other/"write.json", "spent")
        self.blocked(self.plan(), FLAGS, 3, "EXECUTION_BLOCKED")
