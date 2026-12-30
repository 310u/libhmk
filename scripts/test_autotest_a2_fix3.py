"""Synthetic v6 records. All CLI tests are offline."""
from argparse import Namespace
from copy import deepcopy
import json
from pathlib import Path
import tempfile
import unittest
import zipfile

from scripts import test_autotest_a2_fix2 as fix2
from scripts.autotest import offline, records
from scripts.autotest.analyze import analyze
from scripts.autotest.export import share
from scripts.scan_rate_diag import MUX_DIAG1_PATH_NAMES

FIELDS = ("count", "over_period_count", "max_inclusive_cycles", "max_inclusive_seq",
          "inclusive_valid_count", "inclusive_invalid_count", "max_capture_cycles",
          "max_capture_seq", "capture_valid_count", "capture_invalid_count")
METRICS = ("execution_rate", "recovery_rate", "pre_old_only_ppm", "post_old_only_ppm")
FAST = "normal_fast_no"


def sample():
    rec = fix2.dual(fix2.sample())
    rec["phase"]["record"]["total_comparisons"] = 10
    rec["phase"]["retry"] = dict(status="ok", record=dict(
        requested=4, executed=2, recovered=1, pre_old_only=3, post_old_only=1))
    return rec


class Regression(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def export(self, rec, name="share"):
        path = self.root/(name+".zip")
        share(path, rec, analyze(rec), {})
        return path

    def gate(self, path, code):
        out = {}
        args = Namespace(command="analyze", session=path, trial=1, gate=True)
        result = offline.process(args, out)
        self.assertEqual(result or 0, code)
        return out

    def test_flat_capture(self):
        self.check_flat("max_capture_cycles", 2500)

    def test_flat_over(self):
        self.check_flat("over_period_count", 1)

    def test_flat_count(self):
        self.check_flat("count", 99)

    def check_flat(self, key, value):
        rec = sample()
        fix2.diag(rec)["path_"+FAST+"_"+key] = value
        s = analyze(rec)
        self.assertEqual((s["measurement"], s["performance"]), ("INVALID", "INCONCLUSIVE"))
        self.assertIn("A3_RAW_CONFLICT", s["reason_codes"]["measurement"])
        self.gate(self.export(rec), 6)

    def test_retry_export(self):
        rec = sample()
        rec["phase"]["retry"]["record"].update(dict(zip(METRICS, (0.5, 0.5, 300000., 100000.))))
        zipped = self.export(rec)
        retry = analyze(next(records.read_trials(zipped)))["retry"]
        self.assertTrue(set(METRICS) <= retry.keys())
        self.assertEqual(tuple(retry[k] for k in METRICS), (0.5, 0.5, 300000., 100000.))

    def test_matrix(self):
        from scripts.autotest import projection, v6
        self.assertCountEqual(FIELDS, v6.PATH_FIELDS)
        self.assertEqual(set(projection.PATH) - {"max_validity_status", "overrun_evidence"}, set(FIELDS))
        self.assertCountEqual(MUX_DIAG1_PATH_NAMES, ("startup_ht", "restart_ht", FAST, "normal_detailed",
                                                   "primary_fault", "secondary_fault"))
        original = sample()
        self.assertEqual(analyze(original)["performance"], "PASS")
        for name in MUX_DIAG1_PATH_NAMES:
            for field in FIELDS:
                key = f"path_{name}_{field}"
                for flat in (True, False):
                    with self.subTest(path=name, field=field, flat=flat):
                        rec = deepcopy(original)
                        d = fix2.diag(rec)
                        p = d["diag1_paths"][name]
                        self.assertEqual(d[key], p[field])
                        target, k = (d, key) if flat else (p, field)
                        target[k] = (target[k] or 0) + 1
                        self.assert_conflict(rec, key)

    def assert_conflict(self, rec, key=None):
        s = analyze(rec)
        self.assertEqual((s["measurement"], s["performance"]), ("INVALID", "INCONCLUSIVE"))
        self.assertIn("A3_RAW_CONFLICT", s["reason_codes"]["measurement"])
        if key:
            self.assertTrue(any(e["key"] == "diag1.record."+key and e.get("reason") == "A3_RAW_CONFLICT"
                                for e in s["evidence"]))

    def test_types_and_missing(self):
        for field in FIELDS:
            key = f"path_{FAST}_{field}"
            for flat in (True, False):
                with self.subTest(field=field, flat=flat):
                    rec = sample()
                    d = fix2.diag(rec)
                    del (d if flat else d["diag1_paths"][FAST])[key if flat else field]
                    s = analyze(rec)
                    self.assertIn("A3_RAW_MISSING", s["reason_codes"]["measurement"])
                    self.assertNotEqual(s["performance"], "PASS")
            for bad in (True, -1, 2**32, 1.0, "1", None):
                with self.subTest(field=field, bad=bad):
                    rec = sample()
                    both(rec, **{field:bad})
                    self.assert_conflict(rec)

    def test_invalid_pairs_and_counts(self):
        for changes in (dict(inclusive_invalid_count=1), dict(capture_invalid_count=1),
                        dict(max_inclusive_cycles=None, max_inclusive_seq=None),
                        dict(max_capture_cycles=None, max_capture_seq=None),
                        dict(over_period_count=2, max_inclusive_cycles=15552),
                        dict(inclusive_valid_count=0, inclusive_invalid_count=1,
                             max_inclusive_cycles=15552, over_period_count=1)):
            rec = off()
            both(rec, **changes)
            self.assert_conflict(rec)

    def test_off_and_legacy(self):
        rec = off()
        self.assertEqual(analyze(rec)["performance"], "PASS")
        d = fix2.diag(rec)
        d["path_secondary_fault_count"] = 1
        self.assert_conflict(rec)
        self.assertEqual(analyze(fix2.sample())["performance"], "PASS")
        self.assertEqual(analyze(fix2.fix1.a2.synthetic())["performance"], "PASS")

    def test_zero_and_rollover(self):
        rec = off()
        both(rec, count=0, capture_valid_count=0, inclusive_valid_count=0,
             max_capture_cycles=0, max_capture_seq=0, max_inclusive_cycles=0, max_inclusive_seq=0)
        self.assertEqual(analyze(rec)["performance"], "PASS")
        both(rec, max_inclusive_cycles=15552, over_period_count=2**32-1)
        self.assertEqual(analyze(rec)["measurement"], "VALID")
        both(rec, over_period_count=2**31)
        self.assert_conflict(rec)
        both(rec, count=0, inclusive_valid_count=2**32-1, inclusive_invalid_count=1, over_period_count=2**32-1)
        self.assertNotIn("A3_RAW_CONFLICT", analyze(rec)["reason_codes"]["measurement"])

    def test_evidence(self):
        rec = off()
        both(rec, count=2, inclusive_valid_count=2, capture_valid_count=2, max_capture_seq=4)
        self.assertEqual(analyze(rec)["performance"], "PASS")
        d = fix2.diag(rec)
        d["path_normal_fast_no_max_capture_cycles"] = 2500
        d["path_normal_fast_no_max_inclusive_cycles"] = 13501
        rows = {e["key"]: e for e in analyze(rec)["evidence"] if e.get("reason") == "A3_RAW_CONFLICT"}
        for kind, seq, value, expected in (("capture", 4, 2500, 2000), ("inclusive", 3, 13501, 13500)):
            row = rows["diag1.record.path_normal_fast_no_max_"+kind+"_cycles"]
            self.assertEqual((row["seq"], row["value"], row["threshold"], row["file"], row["unit"]),
                             (seq, value, expected, "phase.json", "cycles"))

    def test_boundaries(self):
        for i, (inclusive, capture, over, code) in enumerate((
                (13500, 2000, 0, 0), (13500, 2001, 0, 7), (13501, 2000, 0, 7),
                (15551, 2000, 0, 7), (15552, 2000, 1, 7),
                (15551, 2000, 1, 6), (15552, 2000, 0, 6))):
            with self.subTest(inclusive=inclusive, capture=capture, over=over):
                rec = off()
                both(rec, max_inclusive_cycles=inclusive, max_capture_cycles=capture, over_period_count=over)
                s = self.gate(self.export(rec, str(i)), code)
                self.assertEqual(s["measurement"], "INVALID" if code == 6 else "VALID")
        rec = sample()
        fix2.diag(rec)["path_normal_fast_no_max_capture_cycles"] = 2001
        self.gate(self.export(rec), 6)

    def test_directory_and_zip(self):
        folder = self.root/"trial-0001"/"delivery"
        folder.mkdir(parents=True)
        files = fix2.fix1.acquisition()
        rec = sample()
        zipped = records.archive(self.export(rec))
        fix2.diag(rec)["path_normal_fast_no_count"] = 99
        phase = json.dumps(rec["phase"]).encode()
        for name, data in (files | {"phase.json":phase}).items():
            (folder/name).write_bytes(data)
        self.assertIn("A3_RAW_CONFLICT", self.gate(self.root, 6)["reason_codes"]["measurement"])
        zipped["phase.json"] = phase
        hashes = json.loads(zipped["hashes.json"])
        hashes["phase.json"] = records.digest(phase)
        zipped["hashes.json"] = json.dumps(hashes).encode()
        path = self.root/"changed.zip"
        with zipfile.ZipFile(path, "w") as archive:
            for name, data in zipped.items():
                archive.writestr(name, data)
        for i in range(3):
            s = self.gate(path, 6)
            self.assertIn("A3_RAW_CONFLICT", s["reason_codes"]["measurement"])
            if i < 2:
                path = self.export(next(records.read_trials(path)), str(i))

    def test_retry_limits(self):
        for key, affected in (("requested", (0,)), ("executed", (0, 1)), ("recovered", (1,)),
                              ("pre_old_only", (2,)), ("post_old_only", (3,)), ("total_comparisons", (2, 3))):
            for bad in (None, True, -1, 2**32, 1.0, "wrong", "absent", 0):
                with self.subTest(key=key, value=bad):
                    rec = sample()
                    phase = rec["phase"]
                    target = phase["record"] if key == "total_comparisons" else phase["retry"]["record"]
                    if bad == "absent":
                        del target[key]
                    else:
                        target[key] = bad
                    expected = [0.5, 0.5, 300000., 100000.]
                    for i in affected:
                        expected[i] = 0.0 if bad == 0 and key not in ("requested", "total_comparisons") and not (
                            key == "executed" and i == 1) else None
                    self.assert_metrics(analyze(rec), expected)

    def assert_metrics(self, summary, expected):
        retry = summary["retry"]
        for key, value in zip(METRICS, expected, strict=True):
            self.assertIn(key, retry)
            if value is None:
                self.assertIsNone(retry[key])
            else:
                self.assertIs(type(retry[key]), float)
                self.assertAlmostEqual(retry[key], value, delta=1e-12)

    def test_non_integral_and_max(self):
        rec = sample()
        rec["phase"]["retry"]["record"].update(requested=3, executed=1, recovered=0)
        self.assert_metrics(analyze(rec), (1/3, 0., 300000., 100000.))
        maximum = 2**32-1
        rec["phase"]["record"]["total_comparisons"] = maximum
        rec["phase"]["retry"]["record"].update(requested=maximum, executed=maximum, recovered=maximum,
                                                pre_old_only=maximum, post_old_only=0)
        self.assert_metrics(analyze(rec), (1., 1., 1000000., 0.))

    def test_retry_unavailable(self):
        for block in (None, {}, {"status": "ok", "record": None}):
            rec = sample()
            rec["phase"]["retry"] = block
            self.assert_metrics(analyze(rec), [None]*4)
        for status in ("unsupported", "error", "disabled"):
            rec = sample()
            rec["phase"]["retry"]["status"] = status
            self.assert_metrics(analyze(rec), [None]*4)

    def test_fault_path_excluded_from_thresholds(self):
        rec = off()
        d = fix2.diag(rec)
        p = d["diag1_paths"]["primary_fault"]
        p.update(count=1, inclusive_valid_count=1, capture_valid_count=1, max_inclusive_cycles=16000,
                 max_inclusive_seq=5, max_capture_cycles=2500, max_capture_seq=5, over_period_count=1)
        for key in FIELDS:
            d["path_primary_fault_"+key] = p[key]
        self.assertEqual(analyze(rec)["performance"], "PASS")

    def test_retry_roundtrip(self):
        expected = (0.5, 0.5, 300000., 100000.)
        for i, saved in enumerate(((), expected, (9.,)*4, ("Private_Retry_Note",)*4)):
            rec = sample()
            counters = rec["phase"]["retry"]["record"].copy()
            rec["phase"]["retry"]["record"].update(dict(zip(METRICS, saved)))
            original = deepcopy(rec)
            first = analyze(rec)
            self.assert_metrics(first, expected)
            for j in range(2):
                path = self.export(rec, f"{i}-{j}")
                if not j:
                    self.assertEqual(rec, original)
                files = records.archive(path)
                self.assertFalse(any(b"Private_Retry_Note" in v for v in files.values()))
                self.assertEqual(json.loads(files["phase.json"])["retry"]["record"], counters)
                rec = next(records.read_trials(path))
                for s in (analyze(rec), json.loads(files["summary.json"])):
                    self.assert_metrics(s, expected)
                    for key in ("measurement_id", "conditions", "measurement", "performance", "delivery", "reason_codes"):
                        self.assertEqual(s[key], first[key])
                    self.assertNotEqual(s["verification"], "verified")


def both(rec, **changes):
    d = fix2.diag(rec)
    d["diag1_paths"][FAST].update(changes)
    d.update({"path_"+FAST+"_"+key:value for key, value in changes.items()})


def off():
    rec = sample()
    rec["variant"] = "off"
    d = fix2.diag(rec)
    d["diag1_post_a2"].update(enabled=False, paths=dict.fromkeys(MUX_DIAG1_PATH_NAMES))
    for key in d:
        if key.startswith("post_a2_"):
            d[key] = None
    d["post_a2_enabled"] = 0
    return rec
