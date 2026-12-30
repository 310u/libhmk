"""Offline GUID generation, descriptor and immutable plan tests."""
import json
import os
import shutil
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
from uuid import UUID

from scripts import generate_metadata as metadata
from scripts import ms_os_20
from scripts.autotest import guid
from scripts import test_autotest_a1_fix1 as a1
from scripts.autotest import __main__ as cli, build, reuse
from scripts.autotest.common import Stop

ONE = "{12345678-ABCD-0000-0000-ABCDEF012345}"
TWO = "{FEDCBA98-0123-FFFF-FFFF-9876543210AB}"
OPTION = "--ms-os-20-guid"


class Generation(unittest.TestCase):
    def test_random(self):
        with patch.object(metadata, "uuid4", side_effect=[UUID(ONE), UUID(TWO)]) as generate:
            self.assertNotEqual(metadata.ms_os_20_guid_def(), metadata.ms_os_20_guid_def())
            self.assertEqual(generate.call_count, 2)

    def test_option(self):
        for variant in ("off", "on"):
            for value in (ONE, ONE.lower(), ONE[1:-1].lower()):
                with patch.object(sys, "argv", ["cli", "build", "--session", "s", "--variant", variant,
                                                OPTION, value]):
                    self.assertEqual(cli.parse().ms_os_20_guid, ONE)

    def test_explicit(self):
        with patch.object(metadata, "uuid4", return_value=UUID(ONE)):
            expected = metadata.ms_os_20_guid_def()
        with patch.object(metadata, "uuid4", side_effect=AssertionError):
            self.assertEqual(metadata.ms_os_20_guid_def(ONE.lower()), expected)
            self.assertEqual(expected.count("U16_TO_U8S_LE"), 40)
            with self.assertRaises(ValueError):
                metadata.ms_os_20_guid_def("';")

    def test_workspace(self):
        root = Path(__file__).resolve().parents[1]
        work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (work/"include").mkdir()
        (work/"keyboards"/build.KB).mkdir(parents=True)
        shutil.copyfile(root/"keyboards"/build.KB/"keyboard.json", work/"keyboards"/build.KB/"keyboard.json")
        shutil.copyfile(root/"setup.py", work/"setup.py")
        shutil.copytree(root/"scripts", work/"scripts", ignore=shutil.ignore_patterns("__pycache__"))
        # Exercise both imports and actual pre-script with a synthetic SCons environment.
        pre = """
import sys, runpy
sys.path.insert(0, 'scripts')
class Env:
    def GetProjectOption(self, name):
        return 'mochiko40he' if name == 'custom_keyboard_name' else 'yes'
runpy.run_path('scripts/metadata.py', init_globals={'Import':lambda name:None,'env':Env()})
"""
        env = dict(os.environ, MS_OS_20_GUID=TWO, LIBHMK_MS_OS_20_GUID=TWO)
        original = ms_os_20.workspace_guid(build.KB)
        for value in (ONE, TWO, None):
            with guid.generation(work, build.KB, value):
                for script in (["setup.py", "-k", build.KB], ["-c", pre]):
                    # Deterministic fallback, distinct from both explicit inputs.
                    inject = "import uuid; uuid.uuid4=lambda: uuid.UUID(int=0); "
                    if script[0] == "setup.py":
                        code = inject+"import runpy; runpy.run_path('setup.py',run_name='__main__')"
                        args = ["-c", code, "-k", build.KB]
                    else:
                        args = ["-c", inject+pre]
                    result = subprocess.run([sys.executable, *args], cwd=work, env=env,
                                            capture_output=True, text=True, timeout=20)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertEqual(guid.header(work/"include/metadata.h"), value or "{"+str(UUID(int=0))+"}")
                self.assertEqual(ms_os_20.workspace_guid(build.KB), original)
                self.assertIsNone(ms_os_20.workspace_guid("other"))
            self.assertFalse((work/ms_os_20.MARKER).exists())

    def test_cleanup(self):
        work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        before = dict(os.environ)
        with self.assertRaisesRegex(RuntimeError, "failed"):
            with guid.generation(work, build.KB, ONE):
                raise RuntimeError("failed")
        self.assertFalse((work/ms_os_20.MARKER).exists())
        with self.assertRaisesRegex(Stop, "GUID_INPUT_CHANGED"):
            with guid.generation(work, build.KB, ONE):
                (work/ms_os_20.MARKER).write_text("{}")
        self.assertEqual(dict(os.environ), before)

    def test_descriptor(self):
        prop = a1.base.descriptor()
        self.assertEqual(len(prop), 132)
        for pad in (b"", b"x"*100, TWO.encode("utf-16le")):
            self.assertEqual(guid.descriptor(pad+prop), (ONE, len(pad)+52))
        for bad in (b"", prop*2, prop[:-1], prop[:-1]+b"x", TWO.encode("utf-16le"),
                    *(prop[:i]+bytes([prop[i]^1])+prop[i+1:] for i in (0, 2, 4, 6, 8, 50, 52, 53, 128))):
            with self.assertRaises(Stop) as error:
                guid.descriptor(bad)
            self.assertEqual(error.exception.code, 4)

    def test_header(self):
        work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        path = work/"metadata.h"
        request = dict(requested=None, setup=TWO)
        macro = metadata.ms_os_20_guid_def(ONE)
        path.write_text(macro)
        app = a1.base.descriptor()
        info = guid.provenance(app, path, request)
        self.assertEqual((info["ms_os_20_guid"], info["guid_mode"]), (ONE, "random"))
        for requested, setup in ((TWO, TWO), (ONE, TWO)):
            with self.assertRaisesRegex(Stop, "GUID_MISMATCH"):
                guid.provenance(app, path, dict(requested=requested, setup=setup))
        for bad in ("", macro[:-1], macro+"\n"+macro, metadata.ms_os_20_guid_def(TWO)):
            path.write_text(bad)
            with self.assertRaisesRegex(Stop, "GUID_HEADER"):
                guid.provenance(app, path, request)


class Commands(a1.CommandCase):
    def test_invalid(self):
        values = ("", " "+ONE, ONE+" ", ONE+"\n", ONE[1:], ONE[:-1], ONE.replace("-", ""),
                  ONE.replace("1", "１"), ONE.replace("A", "G"), "urn:uuid:"+ONE, "/tmp/"+ONE,
                  ONE[1:-2], ONE+'";', "{"+ONE+"}")
        with patch.object(build, "build") as compiler, patch.object(reuse, "reuse") as copy:
            for value in values:
                self.command(2, "build", "--variant", "off", OPTION, value)
            for args in ((OPTION, ONE, OPTION, TWO), ("--ms-os-20", ONE),
                         ("--reuse-build", self.trial, OPTION, ONE)):
                self.command(2, "build", "--variant", "on", *args)
            for args in (("plan", "--variant", "off"), ("run", "--plan-id", "x"),
                         ("measure", "--variant", "off", "--startup", "already_running"),
                         ("init", "--port", "1-4")):
                self.command(2, *args, OPTION, ONE)
            compiler.assert_not_called()
            copy.assert_not_called()
        self.assertEqual(list(self.session.glob("trial-*")), [self.trial])
        self.assertFalse(self.hw.calls)

    def test_plan_and_copy(self):
        plan = self.command(0, "plan", "--variant", "off", "--no-write")["plan"]
        self.assertEqual((plan["guid_mode"], plan["ms_os_20_guid"]), ("explicit", ONE))
        dest = self.root/"copy"
        dest.mkdir()
        reuse.copy_artifacts(self.trial, dest, self.manifest)
        self.assertEqual(reuse.verify(dest, self.manifest, self.runner)["ms_os_20_guid"], ONE)
        (dest/"guid.json").write_text("{}")
        with self.assertRaisesRegex(Stop, "ARTIFACT_CHANGED"):
            reuse.verify(dest, self.manifest, self.runner)

    def test_manifest_guard(self):
        pid = self.plan()
        for key, value in (("ms_os_20_guid", TWO), ("guid_mode", "random"), ("guid_offset", 123)):
            previous = self.manifest[key]
            self.manifest[key] = value
            self.write_manifest()
            self.blocked(pid, a1.FLAGS, 3, "GUID_PROVENANCE")
            self.manifest[key] = previous
        del self.manifest["guid_mode"]
        self.write_manifest()
        self.blocked(pid, a1.FLAGS, 3, "REBUILD_REQUIRED")

    def test_plan_and_artifact_guard(self):
        pid = self.plan()
        for name in ("firmware.bin", "metadata.h", "guid.json"):
            path = self.trial/name
            old = path.read_bytes()
            path.write_bytes(b"invalid")
            self.blocked(pid, a1.FLAGS, 3, "ARTIFACT_CHANGED")
            path.write_bytes(old)
        path = self.session/(pid+".json")
        plan = cli.load(path)
        plan["ms_os_20_guid"] = TWO
        path.write_text(json.dumps(plan))
        self.blocked(pid, a1.FLAGS, 3, "INVALID_PLAN")

    def test_no_write(self):
        for old in (a1.base.firmware(guid=TWO), self.hw.data[:-17]+b"z"+self.hw.data[-16:]):
            hw = a1.Offline(self)
            hw.old = old
            path = Path(self.enterContext(tempfile.TemporaryDirectory()))
            with self.assertRaisesRegex(Stop, "READ_ONLY_MISMATCH"):
                a1.dfu.deliver(path, hw, hw.data, hw.data, "off", self.fail, no_write=True)
            self.assertEqual(hw.transfers(), ["-U"])

    def test_failed_build(self):
        def isolate(work, before):
            (work/"include").mkdir(parents=True)
            (work/"include/metadata.h").write_text(metadata.ms_os_20_guid_def(ONE))

        def run(*args, **kwargs):
            if args[-1] == "-v":
                (self.session/"trial-0002/workspace/include/metadata.h").write_text(
                    metadata.ms_os_20_guid_def(TWO))

        with (patch.object(reuse, "isolate", isolate), patch.object(build, "Runner", return_value=run),
              patch.object(build, "source", return_value={}), patch.object(build, "generated", return_value={})):
            result = self.command(4, "build", "--variant", "on", OPTION, ONE)
        self.assertIn("GUID_FINAL_MISMATCH", str(result))
        failed = self.session/"trial-0002"
        self.assertFalse((failed/"manifest.json").exists())
        self.assertFalse((failed/"workspace"/ms_os_20.MARKER).exists())
        self.command(2, "plan", "--variant", "on", "--no-write")
        self.assertFalse(self.hw.calls)
