"""Bind child A2 sessions and independent build gates to one plan."""
import fcntl
import re
from contextlib import contextmanager

from . import candidate, reuse, build
from .campaign import load
from .common import ROOT, require, save, digest
from .records import identifier

BUILD_LOCK = ROOT/"setup.py"


@contextmanager
def inputs(c):
    token = reuse.overlay.set(candidate.overlay(c))
    try:
        yield
    finally:
        reuse.overlay.reset(token)


def a2(root, command, *args, binding=None):
    from . import __main__ as cli
    options = cli.parse([command,"--session",str(root),*map(str,args)])
    options.binding = binding or {}
    out = dict(status="OK", artifacts=[], reason_code=None)
    cli.process(options,out)
    return out


def dry(root, child):
    args = ["--no-write"] if child["plan"]["no_write"] else []
    result = a2(root,"run","--plan-id",child["plan_id"],*args)
    require(result["status"] == "DRY_RUN" and result["plan"] == child["plan"]
            and not result["plan"]["blocked"], "CHILD_PLAN",8)


def check_logs(folder):
    logs = {}
    for path in folder.glob("*.argv"):
        argv = load(path)
        if "unittest" in argv or argv[:2] == ["pio","test"]:
            logs["python" if "unittest" in argv else "native"] = path.with_suffix(".log").read_text()
    py = logs["python"]
    require(re.search(r"Ran [1-9]\d* tests",py) and
            re.search(r"^OK(?: \(skipped=1\))?$",py,re.M)
            and ("skipped=" not in py or "cppcheck is not installed" in py), "PYTHON_TESTS",4)
    candidate.native_log(logs["native"])


def prepare(c, flash, proceed):
    c.guard()
    s,p = c.state,c.policy
    require(s["state"] == "PROPOSED", "NOT_PROPOSED",8)
    candidate.check_saved(c)
    n = s["hypothesis"]["boots"]
    require(n <= s["remaining"]["boots"] and int(flash) <= s["remaining"]["writes"], "BUDGET",8)
    require(not flash or s["recovery_image"], "RECOVERY_REQUIRED")
    c.charge("trials","PROPOSED",s["candidate_id"],active=True)
    try:
        with inputs(c):
            assemble(c,flash,proceed,n,p)
    except Exception as exc:
        c.record("FAILED",active=False,last_failure=str(exc),stop_reason="BUILD_FAILED")
        raise


def assemble(c,flash,proceed,n,p):
    folder = c.folder
    s = c.state
    children = []
    flags = [item for k,v in p["conditions"].items() for item in ("--"+k,v)]
    counts = [1,n-1] if flash and n>1 else [n]
    first = folder/"session-1/trial-0001"
    known = c.root/"baseline/recovery.bin"
    if s["device_image"]:
        known = c.root/s["device_file"]
        require(build.input_digest(known) == s["device_image"], "DEVICE_CHANGED",8)
    for i,count in enumerate(counts):
        c.guard()
        write = flash and i == 0
        root = folder/f"session-{i+1}"
        a2(root,"init","--port",p["target"]["port"],"--max-writes",int(write),"--max-trials",count,
           binding=dict(campaign_id=c.config["campaign_id"],candidate_id=s["candidate_id"]))
        mode = ["--reuse-build",first] if i else ["--ms-os-20-guid",p["guid"]]
        result = a2(root,"build","--variant",p["variant"],*mode)
        require(result["checks"].keys() == reuse.CHECKS and all(type(x) is int and x == 0
                for x in result["checks"].values()),"BUILD_CHECK_FAILED",4)
        if not i:
            check_logs(first)
            manifest = load(first/"manifest.json")
            deps = manifest["compiled"]["dependencies"]
            for name,data in reuse.overlay.get().items():
                if data != (ROOT/name).read_bytes():
                    require(deps.get(name) == digest(data),"UNCOMPILED_PATCH",4)
            with BUILD_LOCK.open() as lock:
                fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
                sanitizer = candidate.sanitizer(folder)
            save(folder/"checks.json",dict(build=result,sanitizer=sanitizer))
            c.record("BUILT",seal=[folder/"checks.json",*folder.glob("*.log"),*folder.glob("*.argv"),
                                  *[x for x in folder.glob("*.json") if x.stem.isdigit()]],
                     image=result["sha256"],body=result["body_sha256"])
        args = ["--recovery",known] if write else ["--no-write"]
        if not write and proceed:
            args.append("--continue-on-performance-fail")
        child = a2(root,"plan","--variant",p["variant"],"--repeat",count,*flags,*args)
        require(child["plan"]["sha256"] == c.state["image"] and child["plan"]["body_sha256"] == c.state["body"]
                and child["plan"]["ms_os_20_guid"] == p["guid"],"WRONG_IMAGE",8)
        dry(root,child)
        children.append(dict(name=root.name,plan=child["plan"],plan_id=child["plan_id"]))
    c.guard()
    plan = dict(config=c.config, candidate_id=s["candidate_id"], parent=s["accepted_hash"],
                fingerprint=s["baseline_hash"], remaining=s["remaining"], target=p["target"],
                children=children, boots=n, writes=int(flash), proceed=proceed,
                checks=identifier(load(folder/"checks.json")), diff=s["candidate_diff_sha256"],
                recovery=s["recovery_image"], previous=s["device_image"])
    save(folder/"plan.json",plan)
    c.record("PLANNED",active=False,seal=[folder/"plan.json"],plan_id=identifier(plan),
             last_success="DRY_RUN",session_id=children[0]["plan"]["settings"]["session_id"])
