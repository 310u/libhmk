"""Synthetic offline evidence. Never invoke a real HID or DFU process."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from scripts.autotest import records
from scripts.autotest.analyze import analyze, delta32, ROUTES
from scripts.autotest.common import Stop


def synthetic():
    rec = records.decode({})
    path = dict(count=1, inclusive_valid_count=1, capture_valid_count=1,
                max_inclusive_cycles=13500, max_capture_cycles=2000, over_period_count=0)
    d = dict(reset_id=0, version=6, start_serial=1, c1_active=1,
             c1_config=dict(period_n=1944, tmr2_hz=216000000, hclk_hz=216000000, adc_hz=27000000,
                            reset_id=0, valid=1, start_serial=1),
             diag1_paths={name: dict(path, max_inclusive_seq=i, max_capture_seq=i)
                          for i, name in enumerate(ROUTES, 1)},
             diag1_deferred=dict(complete=True, pending_count=0, dropped_count=0, unprocessed_count=0),
             diag1_post_a2=dict(enabled=False, period_cycles=15552))
    rec.update(trial_id=1, delivery="PASS", build_fingerprint="b"*64, startup="dfu_leave",
               issues=[], variant="off", snapshot=dict(fallback_count=0, published_generations=5),
               phase=dict(record=dict(current_adc_start_path=3, current_start_serial=1, published_since_restart=2),
                          diag1=dict(info=dict(version=6, reset_id=0), status="ok", record=d)))
    return rec


class Analysis(unittest.TestCase):
    def test_threshold(self):
        rec = synthetic()
        self.assertEqual(analyze(rec)["performance"], "PASS")
        d = rec["phase"]["diag1"]["record"]
        del d["diag1_deferred"]
        self.assertEqual(analyze(rec)["performance"], "INCONCLUSIVE")
        d["diag1_paths"]["startup_ht"]["max_capture_cycles"] += 1
        self.assertEqual(analyze(rec)["performance"], "FAIL")
        d["reset_id"] = 1
        self.assertEqual(analyze(rec)["measurement"], "INVALID")
        self.assertEqual(analyze(rec)["performance"], "INCONCLUSIVE")

    def test_counter(self):
        self.assertEqual(delta32(2**32-4, 2), 6)
        self.assertIsNone(delta32(5, 4))

    def test_version_and_timing(self):
        for change in (dict(version=5), dict(diag1_events={"startup_ht": dict(
                core_cycles=10, inclusive_cycles=11, post_core_cycles=3, capture_cycles=2)})):
            rec = synthetic()
            rec["phase"]["diag1"]["record"].update(change)
            self.assertEqual(analyze(rec)["measurement"], "INVALID")


class Comparison(unittest.TestCase):
    def test_sample(self):
        from scripts.autotest.compare import compare
        s = analyze(synthetic())
        s.update(body_sha256="a"*64, session_id="one", usb_c1=0)
        second = dict(s, measurement_id="other")
        result = compare([s, second, s, dict(second, measurement_id="ci", build_kind="ci")])
        self.assertEqual(len(result["groups"]), 2)
        self.assertEqual(result["groups"][0]["all"]["trials"], 2)
        self.assertIsNone(result["groups"][0]["candidates"]["stats"]["usb"]["sample_sd"])
        self.assertIsNone(result["rows"][1]["delta"]["usb"]["relative"])

    def test_archive(self):
        import zipfile
        from scripts.autotest.export import share
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"out.zip"
        rec = synthetic()
        rec["phase"]["secret"] = "/home/user"
        share(path, rec, analyze(rec), {})
        with self.assertRaises(FileExistsError):
            share(path, rec, analyze(rec), {})
        self.assertNotIn("secret", next(records.read_trials(path))["phase"])
        with zipfile.ZipFile(path, "a") as z:
            z.writestr("../unsafe", "bad")
        with self.assertRaises(Stop):
            records.archive(path)


from scripts import test_autotest_a1_fix1 as a1
from scripts.autotest import dfu, measure


class ReadOnly(a1.CommandCase):
    def test_read_only(self):
        self.hw.data = self.hw.old = a1.base.firmware(131180)
        self.hw.length = 131180
        self.hw.waits.clear()
        self.hw.case = "same"
        delivery = self.trial/"delivery"
        delivery.mkdir()
        result = dfu.deliver(delivery, self.hw, self.hw.data, self.hw.old, "off", self.fail, no_write=True)
        self.assertFalse(result["written"])
        self.assertEqual([a[-3] for a in self.hw.calls if "-s" in a],
                         ["0x08000000:188416", "0x08000000:131180", "0x08000000:131180:leave"])
        self.assertEqual(self.hw.waits, [30])

    def test_read_guard(self):
        session = dfu.Session(self.trial, 131172, no_write=True)
        with self.assertRaises(Stop):
            dfu.transfer(self.hw, dfu.ADDRESS, "-D", "bad", session=session)
        self.assertEqual(self.hw.calls, [])
        plan = self.command(0, "plan", "--variant", "off", "--no-write")
        self.assertNotIn("WRITE_IF_DIFFERENT", plan["plan"]["operations"])
        self.blocked(plan["plan_id"], a1.FLAGS, 3, "PERMISSION_MISMATCH")
        self.blocked(plan["plan_id"], ("--no-write", "--allow-flash"), 2)
        self.command(3, "run", "--plan-id", plan["plan_id"], "--no-write", "--execute")
        self.assertEqual(self.hw.transfers(), ["-U"])
        self.assertFalse((self.trial/"write.json").exists())

    def test_measure(self):
        args = ("measure", "--variant", "off", "--startup", "already_running")
        self.command(0, *args)
        self.assertEqual(self.hw.calls, [])
        self.command(0, *args, "--execute")
        self.assertEqual([a[3] for a in self.hw.calls],
                         ["--mux-fault", "--mux-dma", "--mux-fault", "--mux-phase"])


class Isolated(a1.CommandCase):
    def test_reject_legacy(self):
        from scripts.autotest import reuse
        with self.assertRaisesRegex(Stop, "REBUILD_REQUIRED"):
            reuse.reuse(self.trial, self.root/"dest", "off")

    def test_no_header_swap(self):
        from scripts.autotest import reuse, build
        import shutil
        work = self.trial/"workspace"
        shutil.copytree(self.repo, work)
        (work/"include/metadata.h").write_text("off")
        (self.repo/"include/metadata.h").write_text("on")
        with patch.object(reuse, "ROOT", self.repo):
            self.manifest.update(isolation=1, shared=reuse.shared(), compiled=build.compiled("off", work))
            self.manifest["source"] = build.source(self.runner)
            self.write_manifest()
            plan = self.plan()
            self.blocked(plan, (), 0)
            self.assertEqual((self.repo/"include/metadata.h").read_text(), "on")
            (work/"include/metadata.h").write_text("unknown")
            self.blocked(plan, a1.FLAGS, 3, "SOURCE_CHANGED")
            self.assertEqual((self.repo/"include/metadata.h").read_text(), "on")


class RepeatHarness(a1.CommandCase):
    def setUp(self):
        super().setUp()
        # Git subprocess polling also calls sleep. Quantize the mock clock
        # to binary fractions so a 30 s step always subtracts exactly.
        self.enterContext(patch.object(measure.time, "monotonic", lambda: round(self.hw.clock*1024)/1024))
        self.hw.old = self.hw.data
        self.hw.case = "same"
        self.calls = []
        self.fallback = False

        def runner(folder, code=5):
            audit = a1.common.Runner(folder)

            def run(*args, **kwargs):
                if args[0] == "git":
                    return audit(*args, **kwargs)
                self.calls.append(args)
                rc, log = self.hw(*args, **kwargs)
                if "--mux-fault" in args:
                    args[-1].write_text(json.dumps({"state":"EMPTY","current_reset_id":0}))
                if "--mux-phase" in args:
                    args[-1].write_text(json.dumps(synthetic()["phase"]))
                if "--mux-dma" in args:
                    log = f"published_generations : 4\nfallback_count : {int(self.fallback)}\n"
                # Runner file names represent nanoseconds, including the simulated wait.
                prefix = str(len(self.calls)*1_000_000_000 + round(self.hw.clock*1e9))
                a1.common.save(folder/(prefix+".argv"), list(map(str, args)))
                a1.common.save(folder/(prefix+".json"), {"rc":rc, "end":int(prefix)})
                (folder/(prefix+".log")).write_text(log or "ok")
                return rc, log
            return run

        self.enterContext(patch.object(a1.cli, "Runner", runner))

    def repeat(self, *extra):
        return self.command(0, "plan", "--variant", "off", "--no-write", "--repeat", "3",
                            *extra)["plan_id"]

    def execute(self, code, pid):
        return self.command(code, "run", "--plan-id", pid, "--no-write", "--execute")


class Repeat(RepeatHarness):
    def test_three(self):
        pid = self.repeat()
        result = self.execute(0, pid)
        self.assertEqual(len({x["measurement_id"] for x in result["measurements"]}), 3)
        self.assertEqual(self.hw.transfers(), ["-U"]*9)
        self.assertFalse(list(self.session.glob("trial-*/write.json")))
        before = len(self.calls)
        self.assertEqual(self.execute(3, pid)["reason_code"], "STALE_PLAN")
        self.assertEqual(len(self.calls), before)

    def test_stop(self):
        self.fallback = True
        result = self.execute(8, self.repeat())
        self.assertEqual(result["unperformed"], 2)
        self.assertEqual(self.hw.transfers(), ["-U"]*3)

    def test_continue(self):
        self.fallback = True
        result = self.execute(0, self.repeat("--continue-on-performance-fail"))
        self.assertEqual([x["performance"] for x in result["measurements"]], ["FAIL"]*3)

    def test_limits(self):
        pid = self.repeat()
        interrupted = self.session/"execution-unknown"
        interrupted.mkdir()
        (interrupted/"intent.json").write_text("{}")
        self.assertEqual(self.execute(8, pid)["reason_code"], "INTERRUPTED")
        self.assertFalse(self.calls)


class Limits(a1.CommandCase):
    def test_zero_and_slots(self):
        settings = a1.cli.load(self.session/"session.json")
        settings.update(max_trials=2, max_writes=0)
        for name in ("session.json", "limits.json"):
            (self.session/name).write_text(json.dumps(settings))
        self.command(3, "plan", "--variant", "off")
        self.command(8, "plan", "--variant", "off", "--no-write", "--repeat", 3)
        plan = self.command(0, "plan", "--variant", "off", "--no-write")
        self.assertEqual(plan["plan"]["blocked"], [])
        self.blocked(plan["plan_id"], ("--no-write",), 0)
        settings["max_writes"] = 1
        (self.session/"session.json").write_text(json.dumps(settings))
        self.command(3, "plan", "--variant", "off")

    def test_busy(self):
        import fcntl
        with (self.session/"session.json").open() as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            self.assertEqual(self.command(3, "plan", "--variant", "off")["reason_code"], "BUSY")
        self.delivery.assert_not_called()

    def test_replay_success(self):
        pid = self.plan()
        self.command(0, "run", "--plan-id", pid, *a1.FLAGS)
        calls = len(self.hw.calls)
        denied = self.command(3, "run", "--plan-id", pid, *a1.FLAGS)
        self.assertEqual(denied["blocked"], ["STALE_PLAN", "WRITE_LIMIT"])
        self.assertNotIn("delivery", denied)
        self.assertTrue(denied["previous_execution"]["written"])
        self.assertEqual(len(self.hw.calls), calls)

    def test_stop_file(self):
        pid = self.plan()
        (self.session/"STOP").touch()
        self.blocked(pid, a1.FLAGS, 8, "STOP_REQUESTED")


class References(unittest.TestCase):
    def test_terminal_examples(self):
        from scripts.autotest.compare import compare
        data = json.loads((Path(__file__).parent/"fixtures/autotest_a2/reference.json").read_text())
        samples = []
        for key in ("H02", "H03", "H04", "H05"):
            ht, core, capture, inclusive, interval, seq, fault, usb = data[key]
            summary = analyze(synthetic())
            summary["paths"]["startup_ht"]["max_inclusive_cycles"] = ht
            summary.update(previous=dict(inclusive_cycles=inclusive, next_entry_interval=interval,
                                          capture_cycles=capture, core_cycles=core, adc_seq=seq-1),
                           primary=dict(inclusive_cycles=fault, adc_seq=seq), usb_c1=usb,
                           variant="on" if key=="H04" else "off", session_id=key,
                           measurement_id=key, body_sha256=("b" if key=="H04" else "a")*64)
            samples.append(summary)
        groups = compare(samples)["groups"]
        self.assertEqual(len(groups), 2)
        self.assertEqual(groups[0]["all"]["stats"]["inclusive_cycles"]["median"], 17080)
        self.assertEqual(groups[0]["all"]["stats"]["next_entry_interval"]["median"], 19330)


class Copy(unittest.TestCase):
    def test_variant_already_allocated(self):
        from scripts.autotest import reuse
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        source = root/"source"
        source.mkdir()
        a1.common.save(source/"variant.json", "off")
        a1.common.save(source/"write.json", "never copy")
        expected = a1.common.digest((source/"variant.json").read_bytes())
        for name in ("on", "off"):
            folder = root/name
            folder.mkdir()
            a1.common.save(folder/"variant.json", name)
            manifest = dict(variant="off", files={"variant.json":expected})
            if name == "on":
                with self.assertRaises(Stop):
                    reuse.copy_artifacts(source, folder, manifest)
            else:
                reuse.copy_artifacts(source, folder, manifest)
            self.assertEqual(a1.cli.load(folder/"variant.json"), name)
            self.assertFalse((folder/"write.json").exists())
