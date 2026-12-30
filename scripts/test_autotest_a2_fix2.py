"""Synthetic offline v6 evidence only."""
import json
from pathlib import Path
import tempfile
import unittest
import zipfile

from scripts import test_autotest_a2_fix1 as fix1
from scripts.autotest import records
from scripts.autotest.analyze import analyze
from scripts.autotest.compare import compare, markdown
from scripts.autotest.export import share
from scripts.autotest.v6 import PATH_FIELDS
from scripts.scan_rate_diag import MUX_DIAG1_PATH_NAMES

FAST = "normal_fast_no"
KEY = "post_a2_normal_fast_no_max_entry_to_a3_cycles"


def sample():
    rec = records.decode(fix1.acquisition())
    rec["snapshot"]["requested_delay_us"] = 1
    rec.update(delivery="PASS", build_kind="local", port="1-4", body_sha256="a"*64, build_fingerprint="b"*64)
    return rec


def diag(rec):
    return rec["phase"]["diag1"]["record"]


def route(rec, name=FAST):
    return diag(rec)["diag1_post_a2"]["paths"][name]


def dual(rec):
    d = diag(rec)
    d["post_a2_enabled"] = 1
    for name in MUX_DIAG1_PATH_NAMES:
        p = d["diag1_paths"][name]
        for key in PATH_FIELDS:
            d[f"path_{name}_{key}"] = p.setdefault(key, 0 if key.endswith("count") else None)
        a = route(rec, name)
        prefix = "post_a2_"+name+"_"
        for k in ("count", "invalid_count", "missing_count", "over_period_count",
                  "max_post_a2_cycles", "max_post_a2_seq", "max_entry_to_a3_cycles", "max_entry_to_a3_seq"):
            d[prefix+k] = a.setdefault(k, None)
        for kind in ("max_inclusive", "max_entry_to_a3"):
            event = a.setdefault(kind, None)
            d[prefix+kind+"_valid"] = 1 if event else None
            for k in ("reset_id", "start_serial", "adc_seq", "inclusive_cycles", "post_a2_cycles",
                      "entry_to_a3_cycles", "remaining_cycles", "next_entry_interval"):
                value = event.setdefault(k, None) if event else None
                d[prefix+kind+"_"+k] = value % 2**32 if value is not None else None
    return rec


class Regression(unittest.TestCase):
    def export(self, rec, summary=None):
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"review.zip"
        share(path, rec, summary or analyze(rec), {})
        return path

    def conflict(self, rec, code):
        s = analyze(rec)
        self.assertEqual((s["measurement"], s["performance"]), ("INVALID", "INCONCLUSIVE"))
        self.assertIn(code, s["reason_codes"]["measurement"])

    def test_bounds(self):
        rec = sample()
        route(rec).update(max_post_a2_cycles=20000, max_post_a2_seq=99999)
        self.conflict(rec, "A3_MAX_BOUNDS")

    def test_raw(self):
        rec = dual(sample())
        diag(rec)[KEY] = 100
        self.conflict(rec, "A3_RAW_CONFLICT")

    def test_hash(self):
        s = analyze(sample())
        c = compare([dict(s, body_sha256="unknown"), dict(s, measurement_id="other")])
        self.assertFalse(c["baseline_valid"])
        self.assertEqual(c["baseline_reason"], "INVALID_BODY_SHA256")

    def test_private(self):
        rec = sample()
        rec["phase"]["record"]["private_note"] = "Hidden_Example123"
        with zipfile.ZipFile(self.export(rec)) as z:
            self.assertFalse(any(b"Hidden_Example123" in z.read(n) for n in z.namelist()))

    def test_wait_string(self):
        files = fix1.acquisition()
        files["measurement.json"] = files["measurement.json"].replace(b'30', b'"Example_456"')
        with zipfile.ZipFile(self.export(records.decode(files))) as z:
            self.assertFalse(any(b"Example_456" in z.read(n) for n in z.namelist()))

    def test_single_event(self):
        for key in ("reset_id", "start_serial", "adc_seq", "next_entry_interval", "inclusive_cycles",
                    "remaining_cycles", "post_a2_cycles", "entry_to_a3_cycles"):
            with self.subTest(key=key):
                rec = sample()
                a = route(rec)
                a["max_inclusive"]["next_entry_interval"] = 100
                a["max_entry_to_a3"]["next_entry_interval"] = 100
                a["max_inclusive"][key] += 1
                self.conflict(rec, "A3_SINGLE_EVENT_CONFLICT")
        rec = sample()
        route(rec)["max_post_a2_seq"] += 1
        self.conflict(rec, "A3_SINGLE_EVENT_CONFLICT")

    def test_multi_bounds(self):
        rec = sample()
        a = route(rec)
        p = diag(rec)["diag1_paths"][FAST]
        p.update(count=3, capture_valid_count=3, inclusive_valid_count=3)
        a.update(count=3, valid_count_mod_2_32=3, max_post_a2_seq=10, max_post_a2_cycles=15551)
        self.assertEqual(analyze(rec)["performance"], "PASS")
        a["max_post_a2_cycles"] += 1
        self.conflict(rec, "A3_MAX_BOUNDS")
        a["max_post_a2_cycles"] = 15551
        p["max_inclusive_cycles"] = 16000
        self.conflict(rec, "A3_MAX_BOUNDS")
        a.update(count=2, valid_count_mod_2_32=2, missing_count=1)
        self.assertNotIn("A3_MAX_BOUNDS", analyze(rec)["reason_codes"]["measurement"])

    def test_retained(self):
        rec = sample()
        a = route(rec)
        for kind in ("max_inclusive", "max_entry_to_a3"):
            a[kind]["reset_id"] = 123
        self.assertEqual(analyze(rec)["performance"], "PASS")
        diag(rec)["adc_isr_count"] = 0
        a.update(max_post_a2_seq=123, max_post_a2_cycles=2052)
        s = analyze(rec)
        self.assertEqual(s["measurement"], "PARTIAL")
        self.assertIn("A3_WRAP_UNCERTAIN", s["reason_codes"]["measurement"])

    def test_all_routes(self):
        for name in MUX_DIAG1_PATH_NAMES:
            with self.subTest(name=name):
                rec = sample()
                diag(rec)["diag1_paths"][name] = diag(rec)["diag1_paths"][FAST].copy()
                diag(rec)["diag1_post_a2"]["paths"][name] = route(rec).copy()
                a = route(rec, name)
                a["max_post_a2_cycles"] = 20000
                self.conflict(dual(rec), "A3_MAX_BOUNDS")
                diag(rec)[f"post_a2_{name}_count"] = True
                self.conflict(rec, "A3_RAW_CONFLICT")

    def test_dual_normal(self):
        rec = dual(sample())
        self.assertEqual(analyze(rec)["performance"], "PASS")
        rec = dual(fix1.sample(15747, 1))
        self.assertEqual(diag(rec)["post_a2_normal_fast_no_max_entry_to_a3_remaining_cycles"], 4294967101)
        self.assertEqual(analyze(rec)["measurement"], "VALID")
        self.assertEqual(analyze(rec)["performance"], "FAIL")
        rec = fix1.a2.synthetic()
        self.assertEqual(analyze(rec)["performance"], "PASS")

    def test_dual_anomalies(self):
        for key, value in (("post_a2_enabled", True), ("post_a2_enabled", 0),
                           ("path_normal_fast_no_max_inclusive_seq", 100),
                           ("post_a2_normal_fast_no_max_inclusive_valid", None),
                           ("post_a2_normal_fast_no_max_inclusive_next_entry_interval", 0),
                           ("post_a2_normal_fast_no_max_entry_to_a3_remaining_cycles", -1),
                           ("post_a2_normal_fast_no_max_entry_to_a3_entry_to_a3_cycles", 9),
                           ("post_a2_normal_fast_no_max_entry_to_a3_valid", True),
                           ("post_a2_normal_fast_no_count", 2**32)):
            with self.subTest(key=key):
                rec = dual(sample())
                diag(rec)[key] = value
                self.conflict(rec, "A3_RAW_CONFLICT")
        rec = dual(sample())
        route(rec)["max_entry_to_a3_cycles"] = 1
        self.conflict(rec, "A3_RAW_CONFLICT")
        for side in ("flat", "nested"):
            rec = dual(sample())
            if side == "flat":
                del diag(rec)[KEY]
            else:
                del route(rec)["max_entry_to_a3_cycles"]
            s = analyze(rec)
            self.assertIn("A3_RAW_MISSING", s["reason_codes"]["measurement"])
            self.assertNotEqual(s["performance"], "PASS")

    def test_zip_semantics(self):
        files = records.archive(self.export(dual(sample())))
        phase = json.loads(files["phase.json"])
        phase["diag1"]["record"][KEY] = 100
        files["phase.json"] = json.dumps(phase).encode()
        hashes = json.loads(files["hashes.json"])
        hashes["phase.json"] = records.digest(files["phase.json"])
        files["hashes.json"] = json.dumps(hashes).encode()
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))/"changed.zip"
        with zipfile.ZipFile(path, "w") as z:
            for k, v in files.items():
                z.writestr(k, v)
        self.conflict(next(records.read_trials(path)), "A3_RAW_CONFLICT")

    def test_invalid_hashes(self):
        s = analyze(sample())
        for key in ("body_sha256", "build_fingerprint"):
            for value in (None, "", "unknown", "a", "on", "off", "a"*63, "f"*65, "x"*64, "Ａ"*64,
                          " "+"a"*64, "a"*64+" ", "a"*64+"\n", 1, True, [], "absent"):
                with self.subTest(key=key, value=value):
                    bad = dict(s, measurement_id="bad")
                    if value == "absent":
                        del bad[key]
                    else:
                        bad[key] = value
                    code = "INVALID_"+key.upper()
                    good = dict(s, measurement_id="other")
                    c = compare([bad, s, good])
                    self.assertEqual(c["baseline_reason"], code)
                    self.assertTrue(all(g["reference_only"] for g in c["groups"]))
                    self.assertTrue(all(v == {"absolute":None, "relative":None}
                                        for r in c["rows"] for v in r["delta"].values()))
                    c = compare([s, bad, good])
                    self.assertTrue(c["baseline_valid"])
                    self.assertIn(code, markdown(c))
                    self.assertEqual(c["rows"][1]["excluded"], code)
                    self.assertIsNone(c["rows"][1]["delta"]["ht"]["absolute"])
                    self.assertEqual(c["groups"][0]["all"]["failure_rate"]["denominator"], 2)

    def test_hash_case(self):
        s = analyze(sample())
        other = dict(s, measurement_id="other", body_sha256="A"*64, build_fingerprint="Bb"*32)
        c = compare([s, other])
        self.assertFalse(c["groups"][0]["reference_only"])
        self.assertEqual(len(c["groups"]), 1)
        self.assertEqual(other["body_sha256"], "A"*64)
        self.assertEqual(len(compare([s, dict(other, body_sha256="c"*64)])["groups"]), 2)

    def test_compare_gate(self):
        from argparse import Namespace
        from scripts.autotest.offline import process
        rec = sample()
        rec["body_sha256"] = "unknown"
        baseline = self.export(rec)
        for failure in (0, 1):
            other = sample()
            other["measurement_id"] = "candidate"
            other["snapshot"]["fallback_count"] = failure
            args = Namespace(command="compare", baseline=baseline, trial=[self.export(other)], gate=True)
            out = {}
            self.assertEqual(process(args, out), 6)
            self.assertEqual(out["comparison"]["baseline_reason"], "INVALID_BODY_SHA256")

    def test_projection(self):
        rec = dual(sample())
        for index, node in enumerate((rec["before"], rec["after"])):
            node["record"] = dict(private_note=f"Hidden_{index}", fields=dict(extra="Hidden_Fields"))
        route(rec)["max_inclusive"]["extra"] = [{"label":"Hidden_Array"}]
        diag(rec)["diag1_post_a2"]["paths"]["unknown_path"] = dict(count=3)
        diag(rec)["diag1_deferred"]["extra"] = ["Hidden_Nested"]
        rec["snapshot"]["private_note"] = 123
        rec["acquisition"]["operations"][1]["end_ns"] = "Hidden_Time"
        summary = analyze(rec)
        summary["evidence"].append(dict(file="Hidden_File", key="Hidden_Key", value="Hidden_Data"))
        files = records.archive(self.export(rec, summary))
        for name, data in files.items():
            for marker in ("Hidden_", "extra\"", "private_note", "unknown_path"):
                self.assertNotIn(marker, name)
                self.assertFalse(marker.encode() in data, name)
        self.assertEqual(json.loads(files["phase.json"])["diag1"]["record"][KEY], 15551)
        self.assertIn(b"published_generations: 5", files["snapshot.txt"])

    def test_wait_types(self):
        for value in (False, True, "Alpha_123", -1, float("nan"), float("inf"), {}, [], None):
            with self.subTest(value=value):
                files = fix1.acquisition()
                meta = json.loads(files["measurement.json"])
                files["measurement.json"] = json.dumps(dict(meta, wait_seconds=value)).encode()
                rec = records.decode(files)
                self.assertIn("WAIT_MISSING", rec["issues"])
                saved = records.archive(self.export(rec))
                for name in ("measurement", "acquisition", "summary"):
                    self.assertIsNone(json.loads(saved[name+".json"])["wait_seconds"])
                for name in ("summary", "handoff"):
                    evidence = json.loads(saved[name+".json"])["evidence"]
                    self.assertEqual([e["value"] for e in evidence if e["key"] == "wait_seconds"], [None])

    def test_reexport(self):
        for reason in (None, "WAIT_MISSING", "WAIT_SHORT", "COMMAND_FAILED", "A3_RAW_CONFLICT"):
            files = fix1.acquisition()
            if reason == "COMMAND_FAILED":
                files["2.json"] = b'{"rc":1,"end":2}'
            if reason in ("WAIT_MISSING", "WAIT_SHORT"):
                files["measurement.json"] = files["measurement.json"].replace(
                    b"30", b"null" if reason == "WAIT_MISSING" else b"29")
            rec = dual(records.decode(files))
            if reason == "A3_RAW_CONFLICT":
                diag(rec)[KEY] = 100
            initial = analyze(rec)
            for _ in range(2):
                rec = next(records.read_trials(self.export(rec)))
                s = analyze(rec)
                for key in ("measurement_id", "conditions", "measurement", "performance", "wait_seconds"):
                    self.assertEqual(s[key], initial[key])
                if reason:
                    self.assertIn(reason, s["reason_codes"]["measurement"])
                self.assertIsNone(s["build_fingerprint"])
                self.assertNotEqual(s["verification"], "verified")

    def test_typed_conflict_survives_projection(self):
        rec = dual(sample())
        diag(rec)["post_a2_secondary_fault_max_inclusive_valid"] = "Hidden_Invalid"
        self.conflict(rec, "A3_RAW_CONFLICT")
        for _ in range(2):
            path = self.export(rec)
            self.assertFalse(any(b"Hidden_Invalid" in v for v in records.archive(path).values()))
            rec = next(records.read_trials(path))
            self.conflict(rec, "A3_RAW_CONFLICT")

    def test_thresholds(self):
        for cycles, count, expected in ((15551, 0, "PASS"), (15552, 1, "FAIL"), (16000, 1, "FAIL"),
                                        (15551, 1, "INCONCLUSIVE"), (16000, 0, "INCONCLUSIVE")):
            with self.subTest(cycles=cycles, count=count):
                self.assertEqual(analyze(dual(fix1.sample(cycles, count)))["performance"], expected)

    def test_missing_hash_gate(self):
        from argparse import Namespace
        from scripts.autotest.offline import process
        rec = sample()
        rec["build_fingerprint"] = None
        candidate = sample()
        candidate["measurement_id"] = "candidate"
        args = Namespace(command="compare", baseline=self.export(rec), trial=[self.export(candidate)], gate=True)
        self.assertEqual(process(args, {}), 6)
        args.baseline, args.trial = args.trial[0], [args.baseline]
        out = {}
        self.assertEqual(process(args, out) or 0, 0)
        self.assertIn("INVALID_BUILD_FINGERPRINT", markdown(out["comparison"]))
