"""Trusted executor entry point. No CLI, policy or file can install a broker."""
from contextvars import ContextVar
import math
import time

from . import candidate, planning
from .campaign import load
from .common import Stop, require
from .records import identifier

current = ContextVar("execution", default=None)


def notify(stage, **details):
    callback = current.get()
    if callback:
        callback(stage, **details)


class Monitor:
    def __init__(self,c,plan,broker):
        self.c,self.plan,self.broker = c,plan,broker
        self.pid = identifier(plan)
        self.scope = dict(plan_id=self.pid, campaign_id=c.config["campaign_id"],
                          candidate_id=c.state["candidate_id"], policy=c.config["policy"],
                          target=plan["target"], boots=plan["boots"], writes=plan["writes"])
        self.receipt = None

    def check(self):
        self.c.guard()
        require(self.broker is not None and self.broker.isolated() is True,"ISOLATION_REQUIRED",8)
        grant = self.broker.verify(self.receipt)
        require(type(grant) is dict and identifier(grant.get("scope")) == identifier(self.scope)
                and type(grant.get("expires")) in (int,float) and math.isfinite(grant["expires"])
                and grant["expires"] > time.time(),"AUTHORIZATION",8)

    def __call__(self,stage,**details):
        c = self.c
        s = c.state
        if stage == "BOOT":
            self.check()
            require(len(s["measurements"]) < self.plan["boots"],"BOOT_LIMIT",8)
            c.charge("boots","BOOT",details["measurement_id"],**details)
        elif stage == "BACKED_UP":
            c.record(stage,**details)
        elif stage == "WRITING":
            self.check()
            require(s["state"] == "BACKED_UP" and self.plan["writes"] == 1 and
                    not s["skip_reason"],"WRITE_DENIED",8)
            c.charge("writes",stage,self.pid,device_uncertain=True)
        elif stage == "VERIFIED":
            c.record(stage,device_image=s["image"],device_uncertain=False,
                     device_file=str((c.folder/"session-1/trial-0001/firmware.bin").relative_to(c.root)))
        elif stage == "OBSERVED":
            item = details["item"]
            require(item["measurement_id"] == s["measurement_id"],"MEASUREMENT_ID",8)
            c.record("MEASURED",measurements=s["measurements"]+[item],
                     measurement_ids=s.get("measurement_ids",[])+[item["measurement_id"]])
            require(item["delivery"] in ("PASS","PASS_WITH_WARNING") and
                    item["measurement"] == "VALID" and item["performance"] in ("PASS","FAIL"),
                    "INVALID_MEASUREMENT",6)
            if len(c.state["measurements"]) < self.plan["boots"]:
                require(item["performance"] == "PASS" or self.plan["proceed"],"PERFORMANCE_STOP",8)
        elif stage != "CHECK":
            c.record(stage,**details)
        self.check()


def run(c,pid,execute=False,mode=None,broker=None):
    s = c.state
    require(s["state"] == "PLANNED" and pid == s["plan_id"],"STALE_PLAN",8)
    c.guard()
    candidate.check_saved(c)
    plan = load(c.folder/"plan.json")
    require(identifier(plan) == pid and plan["remaining"] == s["remaining"] and
            plan["candidate_id"] == s["candidate_id"] and plan["config"] == c.config,"INVALID_PLAN",8)
    require(not execute or mode == ("flash" if plan["writes"] else "read"),"PERMISSION",8)
    with planning.inputs(c):
        for child in plan["children"]:
            root = c.folder/child["name"]
            require(not any(root.glob("execution-*")) and not any(root.glob("trial-*/delivery"))
                    and not any(root.glob("trial-*/write.json")), "MANUAL_REVIEW",8)
            planning.dry(root,child)
        if not execute:
            return plan
        monitor = Monitor(c,plan,broker)
        monitor.check()
        c.record("INTENT",active=True)
        token = current.set(monitor)
        try:
            monitor.receipt = broker.consume(monitor.scope)
            require(monitor.receipt, "AUTHORIZATION",8)
            for child in plan["children"]:
                monitor.check()
                root = c.folder/child["name"]
                flag = "--no-write" if child["plan"]["no_write"] else "--allow-flash"
                result = planning.a2(root,"run","--plan-id",child["plan_id"],"--execute",flag)
                require(result["stage"] == "COMPLETED","INCOMPLETE",8)
                writes = list(root.glob("trial-*/write.json"))
                require(len(writes) == sum(x["written"] for x in result["measurements"])
                        and all(load(x) == child["plan_id"] for x in writes),"WRITE_RECORD",8)
            require(len(c.state["measurements"]) == plan["boots"],"INCOMPLETE",8)
            evidence = [f for f in c.folder.glob("session-*/**/*") if f.is_file() and
                        ("delivery" in f.parts or f.name in ("write.json","manifest.json","firmware.bin")
                         or f.parent.name.startswith("execution-") or f.name == "history.jsonl")]
            monitor.check()
            c.record("ANALYZED",seal=evidence,active=False,failures=0,last_success="COMPLETED")
        except Exception as exc:
            invalid = str(exc) == "INVALID_MEASUREMENT" or (
                c.state["state"]=="RETURNED" and getattr(exc,"code",None)==6)
            count = s["failures"]+int(invalid)
            c.record("FAILED" if invalid else "MANUAL_REVIEW",active=False,failures=count,
                     last_failure=str(exc),stop_reason="MEASUREMENT_LIMIT" if count >= 2 else "INVALID_MEASUREMENT" if invalid else str(exc))
            raise
        finally:
            current.reset(token)
    return plan
