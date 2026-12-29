"""Synthetic v6 records and mocked repeat sessions. No device access."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

from scripts import test_autotest_a2 as a2
from scripts.autotest import records, session
from scripts.autotest.analyze import analyze
from scripts.autotest.common import Stop
from scripts.autotest.compare import compare, markdown
from scripts.autotest.export import share

ENV = dict(cable="usb01", rgb="static", idle="yes", hmkconf="closed")
ARGS = tuple("--"+k+"="+v for k, v in ENV.items())


def sample(total=15551, over=0):
    rec = a2.synthetic()
    rec.update(conditions=ENV, body_sha256="a"*64, session_id="s", trial_id=1,
               build_kind="local", build_fingerprint="b"*64, port="1-4", delivery="PASS")
    rec["snapshot"].update(requested_delay_us=1, reset_id=0)
    phase = rec["phase"]
    phase["record"].update(current_start_serial=1)
    phase["retry"] = {"record": {"requested": 0}}
    d = phase["diag1"]["record"]
    d.update(start_serial=1, usb_c1_total_count=0)
    d["c1_config"].update(compare_k=540, requested_delay_us=1)
    rec["variant"] = "on"
    routes = {}
    d["diag1_post_a2"].update(enabled=True, paths=routes)
    for seq, name in enumerate((*a2.ROUTES, "primary_fault", "secondary_fault"), 1):
        if name not in a2.ROUTES:
            d["diag1_paths"][name] = dict(count=0)
            routes[name] = dict(count=0, invalid_count=0, missing_count=0,
                                valid_count_mod_2_32=0, over_period_count=0)
            continue
        d["diag1_paths"][name].update(max_inclusive_seq=seq, max_capture_seq=seq)
        cycles = total if name == "normal_fast_no" else 15000
        event = dict(reset_id=0, start_serial=1, adc_seq=seq, inclusive_cycles=13500,
                     post_a2_cycles=cycles-13500, entry_to_a3_cycles=cycles,
                     remaining_cycles=15552-cycles)
        routes[name] = dict(count=1, invalid_count=0, missing_count=0, valid_count_mod_2_32=1,
                            over_period_count=over if name == "normal_fast_no" else 0,
                            max_entry_to_a3_cycles=cycles, max_entry_to_a3_seq=seq,
                            max_post_a2_cycles=cycles-13500, max_post_a2_seq=seq,
                            max_inclusive=event.copy(), max_entry_to_a3=event)
    return rec


def acquisition():
    rec = sample()
    files = {"measurement.json": json.dumps(dict(startup="dfu_leave", wait_seconds=30,
             conditions=ENV, measurement_id="m", trial_id=1, session_id="s")).encode(),
             "phase.json": json.dumps(rec["phase"]).encode()}
    for i, name in enumerate(("before", "snapshot", "after", "phase"), 1):
        flag = dict(snapshot="dma", phase="phase").get(name, "fault")
        files[f"{i}.argv"] = json.dumps(["/home/private", "--mux-"+flag, name+".json"]).encode()
        files[f"{i}.json"] = json.dumps(dict(rc=0, end=i)).encode()
        files[f"{i}.log"] = b"private"
        if flag == "fault":
            files[name+".json"] = b'{"state":"EMPTY","current_reset_id":0}'
    files["snapshot.txt"] = files["2.log"] = b"published_generations: 5\nfallback_count: 0\n"
    return files


class Cases(unittest.TestCase):
    def test_publication(self):
        for n in (2, 300000, 1):
            rec = sample()
            rec["phase"]["record"]["published_since_restart"] = n
            self.assertEqual(analyze(rec)["performance"], "PASS")

    def test_a3(self):
        for value, over, expected in ((16000, 0, "INCONCLUSIVE"), (15551, 1, "INCONCLUSIVE"),
                                      (15551, 0, "PASS"), (15552, 1, "FAIL"), (16000, 1, "FAIL")):
            s = analyze(sample(value, over))
            self.assertEqual(s["performance"], expected)
            if expected == "INCONCLUSIVE":
                self.assertIn("A3_OVER_CONFLICT", s["reason_codes"]["measurement"])

    def test_zip_failure(self):
        files = acquisition()
        files["2.json"] = b'{"rc":1,"end":2}'
        rec = records.decode(files)
        for i in range(3):
            summary = analyze(rec)
            self.assertEqual(summary["measurement"], "INVALID")
            self.assertIn("COMMAND_FAILED", summary["reason_codes"]["measurement"])
            rec = self.roundtrip(rec)

    def roundtrip(self, rec):
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"share.zip"
        share(path, rec, analyze(rec), {})
        with zipfile.ZipFile(path) as z:
            self.assertNotIn(b"private", b"".join(z.read(k) for k in z.namelist()))
        return next(records.read_trials(path))

    def test_baseline(self):
        s = analyze(sample())
        for state in ("INVALID", "PARTIAL"):
            c = compare([dict(s, measurement=state), dict(s, measurement_id="candidate")])
            self.assertTrue(c["groups"][0]["reference_only"])
            self.assertIsNone(c["rows"][1]["delta"]["ht"]["absolute"])
            self.assertIn("BASELINE", markdown(c))


    def test_bad_publication(self):
        for value in (None, True, 0, -1, 2**32, "1", "missing"):
            rec = sample()
            phase = rec["phase"]["record"]
            if value == "missing":
                del phase["published_since_restart"]
            else:
                phase["published_since_restart"] = value
            self.assertIn("PUBLICATION_NOT_CONFIRMED", analyze(rec)["reason_codes"]["measurement"])
        rec = sample()
        rec["phase"]["record"]["current_start_serial"] += 1
        self.assertEqual(analyze(rec)["measurement"], "INVALID")
        rec = sample()
        rec["snapshot"]["published_generations"] = 0
        self.assertEqual(analyze(rec)["measurement"], "PARTIAL")

    def test_a3_inconsistent(self):
        for key, value, reason in (("valid_count_mod_2_32", 3, "A3_COUNT"),
                                   ("max_entry_to_a3_seq", 4, "A3_SEQ"),
                                   ("max_entry_to_a3_cycles", None, "A3_MAX_MISSING"),
                                   ("max_inclusive", None, "A3_EVENT_MISSING"),
                                   ("remaining_cycles", 0, "A3_REMAINING"),
                                   ("post_a2_cycles", 1, "A3_CONFLICT")):
            rec = sample()
            a = rec["phase"]["diag1"]["record"]["diag1_post_a2"]["paths"]["normal_fast_no"]
            target = a if key in a else a["max_entry_to_a3"]
            target[key] = value
            s = analyze(rec)
            self.assertIn(reason, s["reason_codes"]["measurement"])
            self.assertEqual(s["performance"], "INCONCLUSIVE")
        rec = sample()
        rec["phase"]["diag1"]["record"]["diag1_post_a2"]["paths"]["secondary_fault"]["count"] = 1
        self.assertIn("A3_COUNT", analyze(rec)["reason_codes"]["measurement"])

    def test_distinct_maxima(self):
        rec = sample()
        d = rec["phase"]["diag1"]["record"]
        route = d["diag1_post_a2"]["paths"]["normal_fast_no"]
        path = d["diag1_paths"]["normal_fast_no"]
        path.update(count=2, inclusive_valid_count=2, capture_valid_count=2)
        route.update(count=2, valid_count_mod_2_32=2, max_entry_to_a3_seq=5,
                     max_post_a2_cycles=2551, max_post_a2_seq=5)
        route["max_entry_to_a3"].update(adc_seq=5, inclusive_cycles=13000, post_a2_cycles=2551)
        route["max_inclusive"].update(entry_to_a3_cycles=15000, remaining_cycles=552, post_a2_cycles=1500)
        self.assertEqual(analyze(rec)["performance"], "PASS")
        route.update(count=0, valid_count_mod_2_32=0)
        path.update(count=0, inclusive_valid_count=0, capture_valid_count=0)
        self.assertEqual(analyze(rec)["performance"], "PASS")
        route["max_inclusive"]["remaining_cycles"] = 1
        self.assertIn("A3_REMAINING", analyze(rec)["reason_codes"]["measurement"])

    def test_acquisition(self):
        for change, reason in (({}, None), ({"2.log": b""}, "COMMAND_FAILED"),
                               ({"snapshot.txt": b"bad"}, "SNAPSHOT_CONFLICT"),
                               ({"1.json": b'{"rc":0,"end":3}'}, "COMMAND_TIMING"),
                               ({"1.argv": acquisition()["3.argv"]}, "COMMAND_ORDER"),
                               ({"2.argv": acquisition()["1.argv"]}, "COMMAND_ORDER"),
                               ({"measurement.json": acquisition()["measurement.json"].replace(b'30', b'20')},
                                "WAIT_SHORT")):
            rec = records.decode(acquisition() | change)
            summary = analyze(self.roundtrip(rec))
            self.assertEqual(summary["measurement_id"], "m")
            self.assertEqual(summary["conditions"], ENV)
            self.assertEqual(summary["measurement"], analyze(rec)["measurement"])
            if reason:
                self.assertIn(reason, summary["reason_codes"]["measurement"])
                self.assertNotEqual(summary["performance"], "PASS")
            else:
                self.assertEqual(summary["performance"], "PASS")

    def test_archive_integrity(self):
        rec = records.decode(acquisition())
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"out.zip"
        share(path, rec, analyze(rec), {})
        files = records.archive(path)
        for name in ("hashes.json", "acquisition.json", "snapshot.txt"):
            with self.assertRaises(Stop):
                records.decode({k:v for k,v in files.items() if k != name})
        with self.assertRaises(Stop):
            records.decode(files | {"acquisition.json": b"{}"})
        del files["acquisition.json"]
        meta = json.loads(files["measurement.json"])
        del meta["acquisition_version"]
        files["measurement.json"] = json.dumps(meta).encode()
        del files["hashes.json"]
        files["hashes.json"] = json.dumps({k:records.digest(v) for k,v in files.items()}).encode()
        self.assertEqual(analyze(records.decode(files))["measurement"], "PARTIAL")

    def test_comparison(self):
        s = analyze(sample())
        candidate = dict(s, measurement_id="second")
        result = compare([s, candidate, candidate, dict(candidate, measurement_id="bad", measurement="INVALID")])
        self.assertFalse(result["groups"][0]["reference_only"])
        self.assertEqual(result["duplicates"], ["second"])
        self.assertIsNone(result["rows"][1]["delta"]["usb"]["relative"])
        self.assertEqual(result["groups"][0]["all"]["trials"], 2)
        self.assertIn("EXCLUDED_INVALID", markdown(result))
        for key in ENV:
            c = compare([s, dict(candidate, conditions=ENV | {key:"unknown"})])
            self.assertEqual(len(c["groups"]), 2)
            self.assertIn("UNKNOWN_"+key, markdown(c))
        c = compare([s, dict(candidate, conditions=ENV | {"cable":"unknown01"})])
        self.assertIn("DIFFERENT_cable", markdown(c))
        self.assertNotIn("UNKNOWN_cable", markdown(c))
        self.assertFalse(compare([dict(s, session_id=None), candidate])["baseline_valid"])


    def test_gates_and_multi_archive(self):
        from argparse import Namespace
        from scripts.autotest import offline
        work = Path(self.enterContext(tempfile.TemporaryDirectory()))
        rec = records.decode(acquisition())
        rec.update(body_sha256="a"*64, build_fingerprint="b"*64, delivery="PASS")
        for name, code in (("pass", 0), ("fail", 7), ("bad", 6)):
            rec["measurement_id"] = name
            if name == "fail":
                rec["snapshot"]["fallback_count"] = 1
            if name == "bad":
                rec["issues"].append("COMMAND_FAILED")
            path = work/(name+".zip")
            share(path, rec, analyze(rec), {})
            args = Namespace(command="analyze", session=path, trial=1, gate=True)
            self.assertEqual(offline.process(args, {}) or 0, code)
        both = work/"both.zip"
        with zipfile.ZipFile(both, "w") as bundle:
            for name in ("fail", "bad"):
                for file, data in records.archive(work/(name+".zip")).items():
                    bundle.writestr(name+"/"+file, data)
        args = Namespace(command="compare", baseline=both, trial=[work/"pass.zip"], gate=True)
        with self.assertRaisesRegex(Stop, "SELECT_ONE_BASELINE") as err:
            offline.process(args, {})
        self.assertEqual(err.exception.code, 2)
        args.baseline, args.trial = work/"pass.zip", [both]
        self.assertEqual(offline.process(args, {}), 6)

    def test_shared_validation(self):
        rec = records.decode(acquisition())
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"check.zip"
        share(path, rec, analyze(rec), {})
        for key in ("rc", "order", "conditions"):
            files = records.archive(path)
            name = "measurement.json" if key == "conditions" else "acquisition.json"
            data = json.loads(files[name])
            if key == "conditions":
                data["conditions"]["cable"] = "../not-allowed"
            elif key == "order":
                data["operations"].reverse()
            else:
                data["operations"][2]["rc"] = 1
            files[name] = json.dumps(data).encode()
            hashes = json.loads(files["hashes.json"])
            hashes[name] = records.digest(files[name])
            files["hashes.json"] = json.dumps(hashes).encode()
            if key == "conditions":
                with self.assertRaisesRegex(Stop, "INVALID_CABLE"):
                    records.decode(files)
            else:
                self.assertEqual(analyze(records.decode(files))["measurement"], "INVALID")


class Execution(a2.RepeatHarness):

    def test_timeout(self):
        original = a2.dfu.deliver

        def attempt(*args, **kwargs):
            if kwargs["context"]["trial_id"] == 2:
                raise Stop("USB_TIMEOUT", 5)
            return original(*args, **kwargs)

        with patch.object(a2.dfu, "deliver", attempt):
            r = self.execute(5, self.repeat())
        self.assertEqual(r["trial_id"], 2)
        self.assertEqual(r["delivery"], "FAIL")
        self.assertEqual((r["completed"], r["failed"], r["unstarted"]), (1, 1, 1))
        self.assertIn("trial-0002", r["artifacts"][0])
        self.assertFalse((self.session/"trial-0003").exists())
        self.assertFalse(list(self.session.glob("trial-*/write.json")))
        status = self.command(0, "status")
        saved = json.loads((self.session/("execution-"+r["execution_id"])/"result.json").read_text())
        for item in (saved, status["history"][-1], status["trials"][-1]["previous_execution"]):
            for key in ("trial_id", "measurement_id", "stage", "reason_code", "artifacts", "written"):
                self.assertEqual(item[key], r[key])

    def test_conditions(self):
        pid = self.repeat(*ARGS)
        self.assertEqual(pid, self.repeat(*reversed(ARGS)))
        self.assertNotEqual(pid, self.repeat("--cable=x", *ARGS[1:]))
        result = self.execute(0, pid)
        for folder in self.session.glob("trial-*"):
            self.assertEqual(next(records.read_trials(folder))["conditions"], ENV)
        self.assertEqual(result["completed"], 3)

    def test_invalid_args(self):
        args = ("measure", "--variant", "off", "--startup", "already_running")
        for bad in ("--cable=", "--cable=/a", "--cable=_x", "--cable=a\n", "--cable="+"a"*33,
                    "--rgb=low", "--idle=off", "--hmkconf=yes", "--cab=x"):
            self.command(2, *args, bad, "--execute")
        self.command(2, *args, *ARGS, ARGS[0])
        self.assertEqual(self.command(0, *args)["conditions"], dict.fromkeys(ENV, "unknown"))
        self.assertEqual(self.command(0, *args, "--idle=yes")["conditions"]["idle"], "yes")
        self.assertEqual(self.command(0, *args, *ARGS)["conditions"], ENV)
        self.assertFalse(self.calls)

    def test_plan_guard(self):
        pid = self.repeat(*ARGS)
        self.command(2, "run", "--plan-id", pid, "--no-write", *ARGS)
        path = self.session/(pid+".json")
        plan = json.loads(path.read_text())
        plan["conditions"]["rgb"] = "off"
        path.write_text(json.dumps(plan))
        self.assertEqual(self.execute(3, pid)["reason_code"], "INVALID_PLAN")
        del plan["conditions"]
        old = records.identifier(plan)
        (self.session/(old+".json")).write_text(json.dumps(plan))
        self.assertEqual(self.execute(2, old)["reason_code"], "RECREATE_PLAN")
        self.assertFalse(self.calls)

    def test_copy_failure(self):
        with patch.object(session.reuse, "copy_artifacts", side_effect=OSError("COPY")):
            r = self.execute(5, self.repeat())
        self.assertEqual((r["delivery"], r["failed_trial"], r["unstarted"]), ("UNKNOWN", 2, 1))
        self.assertIn("trial-0002", r["artifacts"][0])

    def test_analysis_failure(self):
        with patch.object(session, "analyze", side_effect=ValueError("BAD")):
            r = self.execute(5, self.repeat())
        self.assertEqual((r["delivery"], r["failed_trial"], r["unstarted"]), ("PASS", 1, 2))
        self.assertFalse(r["written"])

    def test_first_timeout(self):
        with patch.object(a2.dfu, "deliver", side_effect=Stop("USB_TIMEOUT", 5)):
            r = self.execute(5, self.repeat())
        self.assertEqual((r["delivery"], r["completed"], r["unstarted"]), ("FAIL", 0, 2))

    def test_stop_between_trials(self):
        def stop(record):
            (self.session/"STOP").touch()
            return analyze(record)

        with patch.object(session, "analyze", stop):
            r = self.execute(8, self.repeat())
        self.assertEqual((r["delivery"], r["completed"], r["unstarted"]), ("UNKNOWN", 1, 2))
        self.assertEqual(r["artifacts"], [])

    def test_invalid_stops_even_with_continue(self):
        with patch.object(session, "analyze", return_value=dict(delivery="PASS", measurement="INVALID",
                                                               performance="INCONCLUSIVE")):
            r = self.execute(6, self.repeat("--continue-on-performance-fail"))
        self.assertEqual(r["reason_code"], "INVALID_MEASUREMENT")
        self.assertFalse((self.session/"trial-0002").exists())

    def test_write_uncertain(self):
        def interrupted(folder, runner, data, known, variant, count_write, **kwargs):
            count_write()
            raise Stop("TRANSFER", 5)

        with patch.object(a2.dfu, "deliver", interrupted):
            r = self.command(5, "run", "--plan-id", self.plan(), *a2.a1.FLAGS)
        self.assertIsNone(r["written"])
        self.assertEqual(self.command(0, "status")["remaining"]["writes"], 0)

    def test_measure_failure_status(self):
        with patch.object(a2.measure, "acquire", side_effect=Stop("NO_SNAPSHOT", 6)):
            r = self.command(6, "measure", "--variant", "off", "--startup", "already_running",
                             *ARGS, "--execute")
        last = self.command(0, "status")["trials"][-1]["previous_execution"]
        self.assertEqual(last["measurement_id"], r["measurement_id"])
        self.assertEqual(last["reason_code"], "NO_SNAPSHOT")
        self.assertEqual(last["conditions"], ENV)
