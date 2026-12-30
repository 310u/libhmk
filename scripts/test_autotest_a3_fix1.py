"""A3 Fix1. Synthetic independent boots, no hardware or private inputs."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch as mock_patch

from scripts import test_autotest_a2 as a2, test_autotest_a3 as old
from scripts.autotest import __main__ as cli, campaign as db, dfu, execution, loop, planning
from scripts.autotest.common import Stop, save
from scripts.autotest import candidate as ca, evaluation as ev

CAP = "diag1.record.diag1_paths.startup_ht.max_capture_cycles"
INC = "diag1.record.diag1_paths.normal_detailed.max_inclusive_cycles"
PATH = "normal_detailed"


def fail(row, *codes):
    row.update(performance="FAIL", reason_codes={"performance": list(codes)})


def samples(value=100, prefix="old"):
    rows = old.cohort(value, prefix)
    for row in rows:
        row.update(reason_codes={"performance":[]}, variant="off", body_sha256=prefix,
                   generation=[0, 1])
        row["paths"][PATH].update(capture_seq=2, detail={})
        row["paths"]["startup_ht"].update(count=1, max_seq=1, capture_seq=1,
                                         max_inclusive=3000, max_capture=1700, detail={})
    return rows


class Regression(unittest.TestCase):
    def setUp(self):
        self.base = samples()
        self.new = samples(80, "new")
        self.h = old.example()[1]

    def judge(self, expected, reason=None, parent=None):
        result = ev.decide(self.base, parent or self.base, self.new, self.h)
        self.assertEqual(result["decision"], expected, result["reasons"])
        if reason:
            self.assertIn(reason, result["reasons"])
        return result

    def test_09_other_route(self):
        self.new[0]["paths"]["startup_ht"]["max_capture"] = 2101
        fail(self.new[0], CAP)
        self.judge("REJECT", "NEW_VIOLATION")

    def test_10_higher(self):
        self.h["direction"] = "higher"
        self.new = samples(115, "new")
        self.judge("HOLD", "INVALID_HYPOTHESIS")

    def test_11_capture_seq(self):
        for row in self.new:
            row["paths"][PATH]["capture_seq"] = 3
        self.judge("HOLD", "STRATA")

    def test_12_unresolved(self):
        for rows, reason in ((self.base,"unresolved_deadline_next_start"),
                             (self.new,"unresolved_stable_reject")):
            for r in rows:
                fail(r, INC)
                r["retry"].update(requested=1, executed=1, attempts=1, unresolved=1,
                                  **{reason:1})
        self.judge("HOLD", "RETRY_STRATA")

    def test_09_frequency(self):
        for rows in (self.base, self.new):
            fail(rows[0], CAP, CAP)
        self.judge("IMPROVED")
        fail(self.new[1], CAP)
        result = self.judge("REJECT", "VIOLATION_RATE")
        self.assertEqual(result["violations"]["parent"][CAP], "INCREASED")
        self.assertEqual(result["performance_groups"]["baseline"]["by_reason"][CAP]["count"], 1)
        self.new += samples(80, "more")
        self.h["boots"] = 6
        result = self.judge("IMPROVED")
        self.assertEqual(result["violations"]["baseline"][CAP], "CONTINUED")
        fail(self.new[0], INC)
        self.judge("REJECT", "NEW_VIOLATION")

    def test_09_only_one_reference(self):
        fail(self.new[0], INC)
        parent = samples(100, "parent")
        fail(parent[0], INC)
        result = self.judge("REJECT", "FAIL_RATE", parent)
        self.assertEqual(result["violations"]["baseline"][INC], "NEW")
        self.assertEqual(result["violations"]["parent"][INC], "CONTINUED")
        fail(self.base[0], INC)
        self.judge("REJECT", "FAIL_RATE", samples(100, "other"))
        self.new = samples(80, "new")
        self.assertEqual(self.judge("ACCEPT")["violations"]["parent"][INC], "RESOLVED")

    def test_09_evidence(self):
        row = self.new[0]
        for status, codes in (("FAIL",None), ("FAIL",[]), ("FAIL",[1]), ("FAIL","broken"),
                              ("FAIL",[" "]), ("PASS",[INC])):
            row.update(performance=status, reason_codes={"performance":codes})
            self.judge("HOLD", "PERFORMANCE_EVIDENCE")
        row["measurement"] = "INVALID"
        self.assertEqual(self.judge("HOLD")["performance_groups"]["candidate"]["total"], 3)
        row["delivery"] = "FAIL"
        self.judge("STOP","DELIVERY")

    def test_10_proposal(self):
        p, h, patch, files = old.example()
        for field in ca.METRICS:
            ca.proposal(h | dict(metric=field), patch, p, h["parent"], files)
            with self.assertRaises(Stop) as err:
                ca.proposal(h | dict(metric=field,direction="higher"), patch, p,h["parent"],files)
            self.assertEqual(err.exception.code, 2)
        for changes in (dict(unit="ms"),dict(metric="bogus"),dict(minimum=True),dict(minimum=0),
                        dict(minimum=-1),dict(tolerance=False),dict(non_regression={"bogus":0}),
                        dict(non_regression={"capture_cycles":True})):
            with self.assertRaises(Stop) as err:
                ca.proposal(h | changes, patch, p, h["parent"], files)
            self.assertEqual(err.exception.code,2)

    def test_10_tolerance(self):
        self.h["non_regression"]["capture_cycles"] = 5
        self.new[0]["paths"][PATH]["max_capture"] = 5
        self.judge("ACCEPT")
        self.new[0]["paths"][PATH]["max_capture"] = 6
        self.judge("REJECT","REGRESSION_capture_cycles")

    def test_11_distinct_sequences(self):
        for seq in (0,3,None):
            for row in self.base+self.new:
                row["paths"][PATH]["capture_seq"] = seq
            if seq is None:
                self.judge("HOLD","MISSING_SEQ")
            else:
                result = self.judge("ACCEPT")
                self.assertEqual({x["seq"] for x in result["table"] if x["field"]=="capture_cycles"}, {seq})
                self.assertEqual(ev.groups(self.new),ev.groups(self.new[::-1]))
        for row in self.new:
            row["paths"][PATH]["capture_seq"] = 3
        self.judge("HOLD","MISSING_SEQ")

    def test_11_detail(self):
        self.h.update(metric="core_cycles")
        for r in self.new + self.base:
            path = r["paths"][PATH]
            path["detail"] = dict(reset_id=0,start_serial=1,path=PATH,adc_seq=2,
                                  inclusive_cycles=path["max_inclusive"],core_cycles=path["max_inclusive"]-5)
        self.judge("ACCEPT")
        for k in ("adc_seq","reset_id","start_serial"):
            detail = self.new[0]["paths"][PATH]["detail"]
            detail[k] += 1
            self.judge("HOLD","DETAIL_GENERATION")
            detail[k] -= 1
        self.h.update(metric="next_entry_interval")
        self.judge("HOLD","NEXT_ENTRY")
        self.h.update(metric="post_a2_cycles")
        self.judge("HOLD","OFF_UNMEASURED")

    def test_11_layers(self):
        self.h["boots"] = 6
        for group, value, name in ((self.new,80,"c"),(self.base,100,"b")):
            extra = samples(value,name)
            for r in extra:
                r["retry"].update(requested=1,skipped_stable=1)
            group.extend(extra)
        self.judge("ACCEPT")
        self.new[-1]["retry"] = old.zero_retry()
        self.judge("HOLD","MISSING")

    def test_12_classification(self):
        for counters in (dict(requested=1,skipped_other=1,skipped_other_detail=3),
                         dict(requested=1,executed=1,recovered=1,attempts=1,recovered_normal=1)):
            for r in self.base+self.new:
                r["retry"] = old.zero_retry() | counters
            self.judge("ACCEPT")
            variants = ([dict(skipped_other_detail=4),dict(skipped_other=0,skipped_cap=1,skipped_other_detail=None)]
                        if "skipped_other" in counters else
                        [dict(attempts=2),dict(recovered_normal=0,recovered_step0=1)])
            for change in variants:
                for r in self.new:
                    r["retry"] = old.zero_retry() | counters | change
                self.judge("HOLD","RETRY_STRATA")

    def test_12_invalid(self):
        cases = [("COUNTER",dict(requested=False)),("COUNTER",dict(recovered=-1)),
                 ("REQUESTED",dict(requested=1)),("EXECUTED",dict(executed=1,requested=1,attempts=1)),
                 ("UNRESOLVED",dict(unresolved_cap=1)),("RECOVERED",dict(recovered_normal=1)),
                 ("ATTEMPTS",dict(attempts=1)),("DETAIL",dict(skipped_other=1,requested=1))]
        for code,change in cases:
            self.new[0]["retry"] = old.zero_retry() | change
            self.judge("HOLD","RETRY_"+code)
        for k in ev.RETRY:
            self.new[0]["retry"] = old.zero_retry()
            del self.new[0]["retry"][k]
            self.judge("HOLD","RETRY_COUNTER")


    def test_mixed_targets_do_not_mask_regression(self):
        self.h["paths"].append("startup_ht")
        fail(self.new[0], CAP)
        self.new[0]["paths"]["startup_ht"]["max_capture"] = 2101
        self.judge("REJECT","NEW_VIOLATION")

    def test_missing_retry_block(self):
        del self.new[0]["retry"]
        self.judge("HOLD","RETRY_COUNTER")

    def test_unknown_conditions(self):
        for r in self.new+self.base:
            del r["conditions"]["rgb"]
        self.judge("HOLD","REFERENCE_ONLY")

    def test_valid_rows_with_unknown_id(self):
        self.new[0]["measurement_id"]=None
        self.judge("HOLD","SAMPLE_COUNT")

    def test_primary_only_in_one_boot(self):
        for r in self.base+self.new:
            r["paths"][PATH].update(max_post=3,post_seq=1,max_a3=100,a3_seq=2)
        self.h["non_regression"]={"entry_to_a3_cycles":0,"post_a2_cycles":0}
        self.judge("HOLD","OFF_UNMEASURED")
        for r in self.new+self.base:
            r.update(variant="on")
            r["conditions"]["variant"]="on"
        self.judge("ACCEPT")
        self.new[0]["paths"][PATH]["post_seq"]=2
        self.judge("HOLD","STRATA")


def diagnostic(mid, value, capture):
    """A2 fixture with independent HT and normal events. No impossible capture > inclusive."""
    record = a2.synthetic()
    record.update(measurement_id=mid, session_id=mid, execution_id=mid, port="1-4",
                  conditions=old.example()[0]["conditions"], verification="verified",
                  build_kind="local",wait_seconds=30, sha256="f"*64,body_sha256="e"*64)
    record["snapshot"].update(rejected_frames=0,requested_delay_us=1)
    record["phase"]["retry"] = dict(status="ok",record=old.zero_retry())
    d = record["phase"]["diag1"]["record"]
    d.update(adc_isr_unknown=0,adc_isr_with_usb=0)
    d["c1_config"].update(compare_k=540,requested_delay_us=1)
    d["diag1_deferred"]["budget_exhausted_count"]=0
    d["diag1_paths"][PATH].update(max_inclusive_cycles=value,max_capture_cycles=20)
    d["diag1_paths"]["startup_ht"].update(max_inclusive_cycles=3000,max_capture_cycles=capture)
    return record


class Integration(unittest.TestCase):
    def setUp(self):
        self.temp = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        p,h,d,files = old.example()
        self.c = db.create(self.temp/"campaign",p,"b"*40)
        base = self.c.root/"baseline"
        save(base/"files.json",files)
        self.c.record("CREATED",initialized=True,accepted_hash=h["parent"],hypotheses=[],patches=[])
        self.h, self.patch = h,d
        self.hardware = self.enterContext(mock_patch.object(dfu,"deliver",side_effect=AssertionError))
        self.addCleanup(self.hardware.assert_not_called)

    def test_saved_direction(self):
        c = self.c
        before = c.state
        with self.assertRaises(Stop):
            ca.propose(c,self.h|dict(direction="higher"),self.patch)
        self.assertEqual(before,c.state)
        self.assertFalse(list((c.root/"candidates").iterdir()))
        ca.propose(c,self.h,self.patch)
        c.state["hypothesis"]["direction"]="higher"
        for state,call in (("PROPOSED",lambda:planning.prepare(c,False,True)),
                           ("PLANNED",lambda:execution.run(c,"x",True,"read")),
                           ("ANALYZED",lambda:ev.evaluate(c))):
            c.state.update(state=state,plan_id="x")
            with self.assertRaisesRegex(Stop,"METRIC_DIRECTION"):
                call()
            self.assertEqual(before["remaining"],c.state["remaining"])
        self.assertFalse((c.folder/"decision.json").exists())

    def test_legacy(self):
        c = self.c
        ca.propose(c,self.h,self.patch)
        prior = dict(decision="ACCEPT",counts={"invalid":0,"fail":0})
        save(c.folder/"decision.json",prior)
        c.record("DECIDED",decision="ACCEPT",accepted=c.state["candidate_id"])
        self.assertEqual(ev.evaluate(c)["decision"],"HOLD")
        args = loop.arguments(cli.Parser(), ["evaluate","--campaign",str(c.root),"--gate"])
        out = {}
        self.assertEqual(loop.process(args, out),6)
        self.assertEqual(out["decision"],"HOLD")
        self.assertEqual(out["report"]["historical"],prior)
        self.assertEqual(db.load(c.folder/"decision.json"),prior)
        with self.assertRaisesRegex(Stop,"REASSESS_PARENT"):
            ca.propose(c,self.h,self.patch)

    def evaluate(self, expected, before=1700, after=1700):
        c = self.c
        ca.propose(c,self.h,self.patch)
        base = c.root/"baseline"
        records = {}
        for i in range(3):
            records[base/str(i)] = diagnostic("base"+str(i),100,before)
            trial = c.folder/"session-1"/f"trial-{i+1:04}"
            trial.mkdir(parents=True)
            rec = diagnostic("new"+str(i),80,after)
            if expected=="STOP":
                rec.update(delivery="FAIL")
            if expected=="HOLD":
                rec["conditions"]["rgb"]="unknown"
            records[trial] = rec
        def provenance(path,s):
            s.update(flags="test",toolchain="test",guid=old.example()[0]["guid"])
        with mock_patch.object(ev,"read_trials",lambda path:[records[path]]),mock_patch.object(ev,"provenance",provenance):
            baseline = ev.collect([base/str(i) for i in range(3)])
            save(base/"boots.json",baseline["boots"])
            c.record("ANALYZED",measurement_ids=["new"+str(i) for i in range(3)],image="f"*64,body="e"*64)
            previous = c.state
            result = ev.evaluate(c)
            self.assertEqual(result["decision"],expected,result["reasons"])
            self.assertEqual(result,db.load(c.folder/"decision.json"))
            evidence = (c.folder/"decision.md").read_text().split("```json\n")[1].split("\n```")[0]
            self.assertEqual(json.loads(evidence),{k:result[k] for k in json.loads(evidence)})
            self.assertEqual(c.state["remaining"],previous["remaining"])
            for k in ("accepted","accepted_hash"):
                self.assertEqual(c.state[k]==previous[k],expected!="ACCEPT")
            if expected!="STOP":
                seq=c.seq
                self.assertEqual(ev.evaluate(c),result)
                self.assertEqual(c.seq,seq)
            return result

    def test_new_failure(self):
        result=self.evaluate("REJECT",after=2101)
        self.assertEqual(result["violations"]["baseline"][CAP],"NEW")
        self.assertEqual(result["counts"]["fail"],3)

    def test_continued(self):
        self.evaluate("IMPROVED",2101,2101)

    def test_accept(self):
        self.evaluate("ACCEPT")

    def test_stop(self):
        self.evaluate("STOP")

    def test_hold(self):
        self.evaluate("HOLD")
