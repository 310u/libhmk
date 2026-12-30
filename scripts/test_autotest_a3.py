"""Offline only. All identities and campaign records here are synthetic."""
from pathlib import Path
import tempfile
import unittest

from scripts.autotest import campaign as db
from scripts.autotest.common import Stop, save


class Ledger(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()/"case"
        self.policy = dict(limits=dict(trials=3, boots=9, writes=1))
        self.c = db.create(self.root, self.policy, "a"*40)

    def test_budget(self):
        with db.locked(self.root) as c:
            c.charge("writes", "WRITING", "x", active=True)
            with self.assertRaises(BlockingIOError), db.locked(self.root):
                self.fail()
        with db.locked(self.root) as c:
            self.assertEqual(c.state["state"], "MANUAL_REVIEW")
            for token in ("x","y"):
                with self.assertRaises(Stop):
                    c.charge("writes", "WRITING", token)

    def test_rollback(self):
        path = self.root/"state.json"
        old = path.read_bytes()
        self.c.charge("trials","PROPOSED","x")
        path.write_bytes(old)
        with self.assertRaisesRegex(Stop,"MANUAL_REVIEW"), db.locked(self.root):
            self.fail()

    def test_handoff(self):
        db.publish(self.root/"handoff.json", {"remaining_writes":10})
        with db.locked(self.root) as c:
            self.assertEqual(c.view()["remaining_writes"], 1)
            save(self.root/"STOP", True)
            with self.assertRaises(Stop):
                c.guard()

from scripts.autotest import candidate as ca
from scripts.autotest.records import identifier


def example():
    file = "src/mux_dma.c"
    patch = dict(file=file,line=1,before="x = y + 1;",after="x = y + 2;")
    p = dict(target=ca.TARGET,limits=dict(trials=3,writes=1,boots=9),allow={file:[1]},
             guid="{12345678-ABCD-0000-0000-ABCDEF012345}", variant="off",
             conditions=dict(idle="yes",hmkconf="closed",rgb="static",cable="usb01"))
    h = dict(parent="a"*64,hypothesis="Reduce cost",reason="Synthetic",paths=["normal_detailed"],
             metric="inclusive_cycles",unit="cycles",direction="lower",minimum=10,tolerance=0,
             non_regression=dict(capture_cycles=0),boots=3,diff_sha256=identifier(patch))
    return p,h,patch,{file:patch["before"]+"\n"}


class Review(unittest.TestCase):
    def test_patch(self):
        p,h,d,files = example()
        self.assertEqual(ca.proposal(h,d,ca.policy(p),h["parent"],files)[d["file"]], d["after"]+"\n")
        for change in (dict(file="../setup.py"),dict(file="/src/mux_dma.c"),dict(line=True),
                       dict(rename="new"),dict(mode=755),dict(after="USB_Reset();"),
                       dict(after="x;\nfoo;"),dict(after=""),dict(after=d["before"])):
            patch = d | change
            with self.assertRaises(Stop):
                ca.proposal(h | dict(diff_sha256=identifier(patch)),patch,p,h["parent"],files)

    def test_policy(self):
        p,h,d,files = example()
        for bad in [p|dict(extra=1),p|dict(target={}),p|dict(allow={"setup.py":[1]}),
                    p|dict(limits=p["limits"]|dict(boots=False)), p|dict(limits=p["limits"]|dict(writes=11))]:
            with self.assertRaises(Stop):
                ca.policy(bad)
        with self.assertRaises(Stop):
            ca.proposal(h,d,p|dict(allow={}),h["parent"],files)

    def test_checks(self):
        for invalid in ("", "0 succeeded in", "bad [SKIPPED]\n693 succeeded in"):
            with self.assertRaises(Stop):
                ca.native_log(invalid)
        ca.native_log("693 succeeded in")

from scripts.autotest import execution as ex
from scripts import test_autotest_a2 as a2
from unittest.mock import patch


class FakeAuthority:
    def isolated(self):
        return True

    def verify(self, receipt):
        return self.grant

    def consume(self,scope):
        if getattr(self,"used",False):
            raise Stop("USED")
        self.used = True
        return "once"


class Execution(a2.RepeatHarness):
    def setUp(self):
        super().setUp()
        p,h,d,files = example()
        self.c = db.create(self.root/"campaign",p,"b"*40)
        self.c.record("PLANNED",candidate_id="x",image="image",active=True)
        self.c.folder.mkdir()
        self.auth = FakeAuthority()
        self.m = ex.Monitor(self.c,dict(target=p["target"],boots=3,writes=1,proceed=True),self.auth)
        self.auth.grant = dict(scope=self.m.scope,expires=1e11)
        token = ex.current.set(self.m)
        self.addCleanup(ex.current.reset,token)

    def test_read_three(self):
        self.fallback = True
        pid = self.repeat("--continue-on-performance-fail")
        self.execute(0,pid)
        self.assertEqual(self.hw.transfers(),["-U"]*9)
        self.assertEqual(self.c.state["remaining"],dict(boots=6,writes=1,trials=3))
        self.assertEqual(len(set(self.c.state["measurement_ids"])),3)
        self.execute(3,pid)
        self.assertEqual(len(self.hw.transfers()),9)

    def test_write_failure(self):
        self.hw.old = self.recovery.read_bytes()
        self.hw.case = "write"
        pid = self.plan()
        self.command(5,"run","--plan-id",pid,"--execute","--allow-flash")
        self.assertTrue((self.trial/"write.json").exists())
        self.assertEqual(self.hw.transfers().count("-D"),1)
        self.assertEqual(self.c.state["remaining"]["writes"],0)
        with db.locked(self.c.root) as c:
            self.assertEqual(c.state["state"],"MANUAL_REVIEW")

    def test_scope(self):
        for grant in (dict(scope={},expires=1e11),dict(scope=self.m.scope,expires=0)):
            self.auth.grant = grant
            with self.assertRaises(Stop):
                self.m.check()
        self.m.broker = None
        with self.assertRaises(Stop):
            self.m.check()
        self.assertFalse(self.hw.calls)

    def test_stop_during_transfer(self):
        self.hw.old = self.recovery.read_bytes()
        pid = self.plan()
        original = self.hw.__class__.__call__
        def transfer(hw,*args,**kwargs):
            if "-D" in args:
                save(self.c.root/"STOP",True)
            return original(hw,*args,**kwargs)
        with patch.object(type(self.hw),"__call__",transfer):
            self.command(8,"run","--plan-id",pid,"--execute","--allow-flash")
        self.assertEqual(self.hw.transfers(),["-U","-D"])
        self.assertEqual(self.c.state["remaining"]["writes"],0)

    def test_single_write(self):
        self.hw.old = self.recovery.read_bytes()
        self.hw.case = "off"
        pid = self.plan()
        self.command(0,"run","--plan-id",pid,"--execute","--allow-flash")
        self.assertEqual(self.hw.transfers(),["-U","-D","-U","-U"])
        self.assertEqual(self.c.state["remaining"]["writes"],0)
        self.assertEqual(self.c.state["device_image"],"image")
        self.command(3,"run","--plan-id",pid,"--execute","--allow-flash")
        self.assertEqual(self.hw.transfers().count("-D"),1)

    def test_same_skip(self):
        self.recovery.write_bytes(self.hw.data)
        pid = self.plan()
        self.command(0,"run","--plan-id",pid,"--execute","--allow-flash")
        self.assertEqual(self.c.state["skip_reason"],"IDENTICAL")
        self.assertEqual(self.c.state["remaining"]["writes"],1)

from scripts.autotest import evaluation as ev


def zero_retry():
    keys = ("requested executed attempts recovered unresolved skipped_global skipped_not_reobservable "
            "skipped_stable skipped_cap skipped_deadline_before_start skipped_other unresolved_global "
            "unresolved_deadline_during unresolved_deadline_next_start unresolved_stable_reject "
            "unresolved_cap unresolved_other recovered_normal recovered_one_step recovered_step0")
    return dict.fromkeys(keys.split(), 0) | {"skipped_other_detail": None}


def cohort(value=100, prefix="base"):
    result = []
    for i in range(3):
        routes = {k:dict(count=0) for k in ca.ROUTES}
        routes["normal_detailed"] = dict(count=1,max_seq=2,capture_seq=2,max_inclusive=value,max_capture=0,detail={})
        result.append(dict(measurement_id=prefix+str(i),delivery="PASS",measurement="VALID",
                           performance="PASS",conditions=dict(startup="dfu_leave",rgb="static",cable="usb01",
                           idle="yes",hmkconf="closed",variant="off",port="1-4",version=6,wait=30,
                           guid=example()[0]["guid"],toolchain="test",flags="test",build_kind="local",
                           build_fingerprint="b"*64,period=15552,period_n=1944,compare_k=540,adc_hz=27000000,
                           hclk_hz=216000000,tmr2_hz=216000000,requested_delay_us=1,delay=1),
                           verification="verified",publications=5,rejected=0,fallback=0,c1_active=True,
                           usb_unknown=0,deferred=dict(complete=True,dropped_count=0,pending_count=0,
                           budget_exhausted_count=0),metrics=dict(primary_seq=None,overlap=0),retry=zero_retry(),
                           reason_codes={"performance":[]},variant="off",generation=[0,1],
                           paths=routes))
    return result


class Evaluation(unittest.TestCase):
    def judge(self,rows,base=None):
        return ev.decide(base or cohort(),cohort(),rows,example()[1])

    def test_boundary(self):
        for x,expected in ((90,"ACCEPT"),(91,"REJECT"),(100,"REJECT"),(110,"REJECT")):
            rows = cohort(x,"new")
            result = self.judge(rows)
            self.assertEqual(result["decision"],expected)
            self.assertEqual(result,self.judge(rows[::-1]))
            self.assertIsNone(result["table"][0]["relative"])
        self.assertEqual(self.judge(cohort(90)[:2])["decision"],"HOLD")
        self.assertEqual(self.judge(cohort(90),cohort(80))["decision"],"REJECT")

    def test_regression(self):
        for field in ("published","overlap","drop","capture","early"):
            rows = cohort(80)
            r = rows[0]
            if field=="published":
                r["publications"]=1
            elif field=="overlap":
                r["metrics"]["overlap"]=1
            elif field=="drop":
                r["deferred"]["dropped_count"]=1
            elif field=="capture":
                r["paths"]["normal_detailed"]["max_capture"]=1
            else:
                r["metrics"]["primary_seq"]=3
                r["performance"]="FAIL"
            self.assertNotIn(self.judge(rows)["decision"],("ACCEPT","IMPROVED"))

    def test_hold(self):
        rows = cohort(80)
        rows[0]["performance"]="FAIL"
        self.assertEqual(self.judge(rows)["decision"],"HOLD")
        rows[0]["reason_codes"]["performance"]=["FIRST_FAULT"]
        self.assertEqual(self.judge(rows)["decision"],"REJECT")
        rows[0]["conditions"]["rgb"]="unknown"
        self.assertEqual(self.judge(rows)["decision"],"HOLD")
        rows = cohort(80)
        for r in rows:
            r["paths"]["normal_detailed"]["count"]=0
        self.assertEqual(self.judge(rows)["decision"],"HOLD")
        rows = cohort(80)
        rows[0]["delivery"]="FAIL"
        self.assertEqual(self.judge(rows)["decision"],"STOP")

    def test_distinct_events(self):
        e=dict(reset_id=1,start_serial=2,adc_seq=3,core_cycles=5,capture_cycles=1,
               post_core_cycles=2,inclusive_cycles=7)
        post=dict(max_entry_to_a3=e|dict(adc_seq=4,post_a2_cycles=5,entry_to_a3_cycles=12))
        self.assertIsNone(ev.event(e,10,post)["interval_minus_a3"])
        with self.assertRaises(Stop):
            ev.event(e|dict(core_cycles=6),10,post)
        self.assertEqual(a2.delta32(0xfffffffe,2),4)

    def test_duplicates(self):
        rec=a2.synthetic()|dict(measurement_id="a",session_id="s",execution_id="e")
        with patch.object(ev,"read_trials",return_value=[rec,rec]):
            self.assertEqual(ev.collect(["."])["duplicates"],["a"])
        with patch.object(ev,"read_trials",return_value=[rec,rec|dict(written=True)]):
            with self.assertRaisesRegex(Stop,"ID_CONFLICT"):
                ev.collect(["."])

import json
import subprocess
import sys
from scripts.autotest import planning, loop


class RoundTrip(unittest.TestCase):
    def setUp(self):
        self.temp=Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.root=self.temp/"campaign"
        (self.temp/"setup.py").touch()
        self.enterContext(patch.object(planning,"BUILD_LOCK",self.temp/"setup.py"))
        self.p,self.h,self.d,files=example()
        self.c=db.create(self.root,self.p,"b"*40)
        base=self.root/"baseline"
        save(base/"files.json",files)
        save(base/"boots.json",cohort())
        save(base/"source.json",{})
        self.c.record("CREATED",initialized=True,accepted_hash="a"*64,baseline_hash="a"*64,
                      recovery_image="c"*64,hypotheses=[],patches=[])
        self.enterContext(patch.object(ca,"fingerprint",return_value={}))
        ca.propose(self.c,self.h,self.d)
        self.calls=[]
        self.enterContext(patch.object(planning,"a2",self.fake))
        self.auth=FakeAuthority()

    def fake(self,root,command,*args,**kwargs):
        if command=="init":
            (root/"trial-0001").mkdir(parents=True)
        elif command=="build":
            folder=root/"trial-0001"
            name=self.d["file"]
            save(folder/"manifest.json",dict(compiled=dict(dependencies={name:db.digest(
                 (self.d["after"]+"\n").encode())})))
            return dict(checks=dict.fromkeys(planning.reuse.CHECKS,0),sha256="f"*64,body_sha256="e"*64)
        elif command=="plan":
            p=dict(settings=dict(session_id=root.name),no_write="--no-write" in args,
                   sha256="f"*64,body_sha256="e"*64,ms_os_20_guid=self.p["guid"],
                   repeat=int(args[args.index("--repeat")+1]),blocked=[])
            save(root/"test.json",p)
            return dict(plan=p,plan_id=identifier(p))
        elif command=="run":
            p=db.load(root/"test.json")
            if "--execute" not in args:
                return dict(plan=p,status="DRY_RUN")
            items=[]
            for i in range(p["repeat"]):
                mid=root.name+str(i)
                trial=root/f"trial-{i+1:04}"
                trial.mkdir(exist_ok=True)
                write=not p["no_write"]
                ex.notify("BOOT",measurement_id=mid,execution_id=root.name,session_id=root.name,trial_id=i+1)
                ex.notify("BACKED_UP",skip_reason=None if write else "IDENTICAL")
                if write:
                    ex.notify("WRITING")
                    save(trial/"write.json",identifier(p))
                    self.calls.append("download")
                self.calls.append("verify")
                for stage in ("VERIFIED","LEFT","RETURNED"):
                    ex.notify(stage)
                item=dict(measurement_id=mid,delivery="PASS_WITH_WARNING",written=write,
                          measurement="VALID",performance="FAIL")
                ex.notify("OBSERVED",item=item)
                items.append(item)
            return dict(stage="COMPLETED",measurements=items)

    def prepare(self,flash=True):
        with patch.object(planning,"check_logs"),patch.object(ca,"sanitizer",return_value="ok"):
            planning.prepare(self.c,flash,True)
        pid=self.c.state["plan_id"]
        plan=ex.run(self.c,pid)
        self.auth.grant=dict(scope=ex.Monitor(self.c,plan,self.auth).scope,expires=1e11)
        return pid

    def test_complete(self):
        pid=self.prepare()
        before=self.c.state["remaining"]
        with self.assertRaisesRegex(Stop,"ISOLATION"):
            ex.run(self.c,pid,True,"flash")
        self.assertEqual(self.c.state["remaining"],before)
        self.assertFalse(self.calls)
        ex.run(self.c,pid,True,"flash",self.auth)
        self.assertEqual(self.calls,["download","verify","verify","verify"])
        self.assertEqual(self.c.state["remaining"],dict(trials=2,writes=0,boots=6))
        with self.assertRaisesRegex(Stop,"STALE"):
            ex.run(self.c,pid,True,"flash",self.auth)
        rows=cohort(110)
        for r,mid in zip(rows,self.c.state["measurement_ids"]):
            r.update(measurement_id=mid,sha256="f"*64,body_sha256="e"*64)
        report=dict(boots=rows,counts={"fail":3},groups=[],occurrence={},comparison={})
        with patch.object(ev,"collect",return_value=report),patch.object(ev.compare,"markdown",return_value=""):
            result=ev.evaluate(self.c)
            self.assertEqual(result["decision"],"REJECT")
            self.assertEqual(ev.evaluate(self.c),result)
        db.publish(self.root/"handoff.json",dict(remaining_writes=10))
        proc=subprocess.run([sys.executable,"-m","scripts.autotest","loop","handoff","--campaign",
                            str(self.root),"--json"],capture_output=True,text=True)
        self.assertEqual(proc.returncode,0,proc.stdout+proc.stderr)
        view=json.loads(proc.stdout)
        self.assertEqual(view["decision"],"REJECT")
        self.assertEqual(view["remaining_writes"],0)
        self.assertNotEqual(view["accepted_hash"],view["device_image"])
        self.assertNotIn("hypothesis",db.load(self.root/"reports/shared.json"))
        with db.locked(self.root) as c:
            patch2=self.d|dict(after="x = y + 3;")
            ca.propose(c,self.h|dict(hypothesis="Other",diff_sha256=identifier(patch2)),patch2)
            with self.assertRaisesRegex(Stop,"BUDGET"):
                planning.prepare(c,True,True)

    def test_read_only(self):
        pid=self.prepare(False)
        ex.run(self.c,pid,True,"read",self.auth)
        self.assertEqual(self.calls,["verify"]*3)
        self.assertEqual(self.c.state["remaining"]["writes"],1)

    def test_corruption(self):
        pid=self.prepare()
        path=self.c.folder/"diff.json"
        path.write_bytes(path.read_bytes().replace(b"+ 2",b"+ 9"))
        with self.assertRaises(Stop):
            ex.run(self.c,pid,True,"flash",self.auth)
        self.assertFalse(self.calls)

    def test_interruption(self):
        pid=self.prepare()
        with patch.object(self.auth,"consume",side_effect=KeyboardInterrupt),self.assertRaises(KeyboardInterrupt):
            ex.run(self.c,pid,True,"flash",self.auth)
        with db.locked(self.root) as c:
            self.assertEqual(c.state["state"],"MANUAL_REVIEW")
            with self.assertRaises(Stop):
                loop.resume(c)
        self.assertFalse(self.calls)

    def test_stop_and_resume(self):
        pid=self.prepare(False)
        with db.locked(self.root):
            self.invoke("stop")
        with self.assertRaisesRegex(Stop,"STOP_REQUESTED"):
            ex.run(self.c,pid,True,"read",self.auth)
        self.invoke("resume","--reviewed")
        self.assertFalse(self.calls)

    def invoke(self,*args):
        p=subprocess.run([sys.executable,"-m","scripts.autotest","loop",*args,"--campaign",str(self.root),
                          "--json"],capture_output=True,text=True)
        self.assertEqual(p.returncode,0,p.stderr+p.stdout)
        return json.loads(p.stdout)

    def test_already_delivered(self):
        pid=self.prepare()
        (self.c.folder/"session-1/trial-0001/delivery").mkdir()
        with self.assertRaisesRegex(Stop,"MANUAL_REVIEW"):
            ex.run(self.c,pid,True,"flash",self.auth)
        self.assertFalse(self.calls)

    def test_gate_failures(self):
        with patch.object(planning,"check_logs",side_effect=Stop("PYTHON_TESTS",4)):
            with self.assertRaises(Stop):
                planning.prepare(self.c,True,True)
        self.assertEqual(self.c.state["remaining"]["trials"],2)
        self.assertFalse(self.calls)

    def test_refuse_old_plan(self):
        self.prepare()
        for mode,pid in (("read",self.c.state["plan_id"]),("flash","old")):
            with self.assertRaises(Stop):
                ex.run(self.c,pid,True,mode,self.auth)
        self.assertFalse(self.calls)

    def test_interrupted_stages(self):
        for stage in ("WRITING","VERIFIED","LEFT","RETURNED","OBSERVED"):
            root=self.temp/stage
            c=db.create(root,self.p,"b"*40)
            c.record("PLANNED",candidate_id="x",image="image",plan_id="stale",active=True)
            c.folder.mkdir()
            m=ex.Monitor(c,dict(target=self.p["target"],boots=1,writes=1,proceed=False),self.auth)
            self.auth.grant=dict(scope=m.scope,expires=1e11)
            m("BOOT",measurement_id="x")
            m("BACKED_UP",skip_reason=None)
            for boundary in ("WRITING","VERIFIED","LEFT","RETURNED","OBSERVED"):
                if boundary=="OBSERVED":
                    m(boundary,item=dict(measurement_id="x",delivery="PASS",measurement="VALID",performance="FAIL"))
                else:
                    m(boundary)
                if stage==boundary:
                    break
            with db.locked(root) as recovered:
                self.assertEqual(recovered.state["state"],"MANUAL_REVIEW")
                self.assertEqual(recovered.state["remaining"]["writes"],0)
                with self.assertRaises(Stop):
                    ex.run(recovered,"stale",True,"flash",self.auth)
        self.assertFalse(self.calls)

    def test_invalid_twice(self):
        original=self.fake
        def invalid(root,cmd,*args,**kw):
            if "--execute" in args:
                ex.notify("BOOT",measurement_id=root.parent.name)
                raise Stop("INVALID_MEASUREMENT",6)
            return original(root,cmd,*args,**kw)
        for i in range(2):
            pid=self.prepare(False)
            with patch.object(planning,"a2",invalid),self.assertRaisesRegex(Stop,"INVALID_MEASUREMENT"):
                ex.run(self.c,pid,True,"read",self.auth)
            if not i:
                loop.resume(self.c)
                d=self.d|dict(after="x = y + 3;")
                ca.propose(self.c,self.h|dict(hypothesis="New",diff_sha256=identifier(d)),d)
                self.d=d
                with self.assertRaisesRegex(Stop,"USED"):
                    self.auth.consume(self.auth.grant["scope"])
                self.auth=FakeAuthority()
        self.assertEqual(self.c.state["stop_reason"],"MEASUREMENT_LIMIT")
        with self.assertRaises(Stop):
            loop.resume(self.c)


class Validation(unittest.TestCase):
    def test_cli(self):
        from scripts.autotest.__main__ import Parser
        for args in ("init --campaign x", "status --campaign x --campaign y",
                     "run --campaign x --plan-id y --execute",
                     "run --campaign x --plan-id y --allow-flash --no-write",
                     "resume --campaign x", "replay --output x"):
            with self.assertRaises(Stop):
                loop.arguments(Parser(),args.split())

    def test_link_and_bad_zip(self):
        import zipfile
        path=Path(self.enterContext(tempfile.TemporaryDirectory()))
        save(path/"regular",{})
        (path/"alias").symlink_to(path/"regular")
        with self.assertRaises(Stop):
            db.load(path/"alias")
        with zipfile.ZipFile(path/"bad.zip","w") as z:
            z.writestr("phase.json","{}")
            z.writestr("hashes.json",'{"phase.json":"bad"}')
        with self.assertRaisesRegex(Stop,"ZIP_HASH"):
            ev.collect([path/"bad.zip"])

    def test_reference_groups(self):
        records=[]
        for i in range(7):
            r=a2.synthetic()|dict(measurement_id=str(i),session_id="s",trial_id=i+1,
                                  variant="on" if i>=4 else "off",verification="recorded_only")
            r["phase"]["diag1"]["record"]["diag1_post_a2"]["enabled"]=i>=4
            records.append(r)
        with patch.object(ev,"read_trials",return_value=records):
            result=ev.collect(["."])
        self.assertEqual(len(result["boots"]),7)
        self.assertEqual(result["decision"],"HOLD")
        self.assertEqual(result["accepted"],0)
        self.assertIn("VARIANT_CONTRAST_ONLY",result["reasons"])

    def test_tampered_policy(self):
        path=Path(self.enterContext(tempfile.TemporaryDirectory()))/"c"
        p=example()[0]
        db.create(path,p,"a"*40)
        db.publish(path/"policy.json",p|dict(variant="on"))
        with self.assertRaisesRegex(Stop,"MANUAL_REVIEW"),db.locked(path):
            self.fail()

    def test_examples(self):
        p,h,d,files=example()
        self.assertEqual(ca.policy(p),p)
        self.assertEqual(identifier(d),h["diff_sha256"])
        self.assertIn(d["file"],ca.proposal(h,d,p,h["parent"],files))

    def test_gate(self):
        for decision,invalid,fail,expected in (("ACCEPT",0,0,0),("HOLD",0,0,6),("HOLD",1,1,6),
                                              ("IMPROVED",0,3,7),("STOP",0,3,8)):
            self.assertEqual(loop.gate(dict(decision=decision,counts=dict(invalid=invalid,fail=fail))),expected)

    def test_generation_and_missing(self):
        record=a2.synthetic()|dict(measurement_id="m",session_id="s",execution_id="e")
        record["phase"]["diag1"]["record"]["reset_id"]=2
        with patch.object(ev,"read_trials",return_value=[record]):
            result=ev.collect(["."])
        self.assertEqual(result["counts"]["invalid"],1)
        self.assertEqual(result["groups"],[])
        self.assertEqual(loop.gate(result),6)

    def test_fault_resolution(self):
        base=cohort()
        for r in base:
            r["performance"]="FAIL"
            r["reason_codes"]["performance"]=["FIRST_FAULT"]
            r["metrics"]["primary_seq"]=3
            r["paths"]["primary_fault"]={"count":1}
        result=ev.decide(base,base,cohort(80,"new"),example()[1])
        self.assertEqual(result["decision"],"HOLD")
        self.assertIn("FAULT_PATH_GONE",result["reasons"])
