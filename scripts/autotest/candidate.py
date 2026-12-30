"""One reviewed replacement. No patch interpreter, hooks or candidate imports."""
import os
import re
import subprocess
import sys
from typing import NamedTuple

from scripts.ms_os_20 import normalize
from . import build, reuse, conditions, device
from .campaign import create, load
from .common import ROOT, Runner, digest, require, save
from .records import identifier

FILES = {"src/mux_diag1.c", "src/mux_dma.c", "src/hardware/at32f405xx/analog.c"}
ROUTES = ("startup_ht", "restart_ht", "normal_fast_no", "normal_detailed",
          "primary_fault", "secondary_fault")
RULE_VERSION = 2


class Metric(NamedTuple):
    value: str
    seq: str
    unit: str = "cycles"
    direction: str = "lower"


METRICS = {
    "inclusive_cycles": Metric("max_inclusive", "max_seq"),
    "capture_cycles": Metric("max_capture", "capture_seq"),
    "post_a2_cycles": Metric("max_post", "post_seq"),
    "entry_to_a3_cycles": Metric("max_a3", "a3_seq"),
    **{k: Metric(k, "adc_seq") for k in ("core_cycles", "other_post_cycles", "next_entry_interval")},
}
TARGET = dict(port=device.PORT, normal=device.NORMAL, dfu=device.DFU)


def keys(obj, names):
    require(type(obj) is dict and set(obj) == set(names.split()), "FIELDS", 2)


def integer(n, low=0, high=2**32-1):
    require(type(n) is int and low <= n <= high, "RANGE", 2)


def policy(p):
    keys(p, "limits target variant guid conditions allow")
    keys(p["limits"], "trials writes boots")
    for name, value in p["limits"].items():
        integer(value, int(name != "writes"), 100 if name == "boots" else 10)
    require(p["target"] == TARGET and p["variant"] in ("off","on") and
            normalize(p["guid"]) == p["guid"] and isinstance(p["allow"], dict)
            and conditions.normalize(p["conditions"]) == p["conditions"], "POLICY", 2)
    for path, lines in p["allow"].items():
        require(path in FILES and type(lines) is list and lines, "FORBIDDEN", 2)
        for line in lines:
            integer(line, 1)
    return p


def fingerprint():
    git = lambda *args: subprocess.check_output(["git", *args], cwd=ROOT)
    require(not git("status","--porcelain","--untracked-files=all","--","src","hardware","include",
                    "lib","linker","boards","keyboards","test","setup.py"), "DIRTY_BASE")
    allowed = {"scripts/autotest/"+n+".py" for n in
               ("campaign","candidate","evaluation","execution","loop","planning")} | {"scripts/test_autotest_a3.py"}
    require(set(git("ls-files","--others","--exclude-standard","--","scripts").decode().splitlines()) <= allowed,
            "UNTRACKED_INPUT")
    return dict(head=git("rev-parse","HEAD").decode().strip(), inputs=build.candidates(),
                setup=build.input_digest(ROOT/"setup.py"),
                tests={str(x.relative_to(ROOT)):build.input_digest(x)
                       for x in (ROOT/"test").rglob("*") if x.is_file()})


def init(root, p, baseline=(), recovery=None):
    policy(p)
    fp = fingerprint()
    files = {name:reuse.safe(ROOT,name).read_text() for name in p["allow"]}
    c = create(root,p,fp["head"])
    base = root/"baseline"
    save(base/"source.json", fp)
    save(base/"files.json", files)
    paths = [base/"source.json",base/"files.json"]
    known = None
    if recovery:
        data = recovery.read_bytes()
        build.body(data)
        known = digest(data)
        paths.append(base/"recovery.bin")
        with paths[-1].open("xb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
    refs = []
    if baseline:
        from .evaluation import collect
        refs = collect(baseline)["boots"]
        for path in baseline:
            if path.is_dir():
                trial = path.parent if path.name=="delivery" else path
                m = load(trial/"manifest.json")
                require(m["source"]["candidates"] == fp["inputs"] and "candidate_overlay" not in m
                        and m["variant"] == p["variant"] and m["ms_os_20_guid"] == p["guid"]
                        and m["checks"].keys() == reuse.CHECKS and not any(m["checks"].values()),
                        "BASELINE_SOURCE",8)
                reuse.verify(trial,m,Runner(base))
        require(len({r["sha256"] for r in refs}) == 1, "BASELINE_IMAGES",8)
    save(base/"boots.json", refs)
    paths.append(base/"boots.json")
    c.record("CREATED", seal=paths, recovery_image=known, baseline_hash=identifier(fp),
             baseline_image=refs[0]["sha256"] if refs else None,
             accepted_image=refs[0]["sha256"] if refs else None, accepted_hash=identifier(fp), initialized=True, hypotheses=[], patches=[])
    return c


def validate_hypothesis(h):
    keys(h, "parent hypothesis reason paths metric unit direction minimum tolerance non_regression boots diff_sha256")
    require(type(h["metric"]) is str and h["metric"] in METRICS, "UNKNOWN_METRIC", 2)
    spec = METRICS[h["metric"]]
    require(h["unit"] == spec.unit and h["direction"] == spec.direction, "METRIC_DIRECTION", 2)
    require(all(type(h[k]) is str and h[k].strip() for k in ("hypothesis", "reason"))
            and type(h["paths"]) is list and h["paths"] and all(k in ROUTES for k in h["paths"])
            and len(set(h["paths"])) == len(h["paths"])
            and type(h["non_regression"]) is dict and h["non_regression"]
            and h["non_regression"].keys() <= METRICS.keys(), "HYPOTHESIS", 2)
    integer(h["minimum"], 1)
    integer(h["boots"], 1, 10)
    for n in [h["tolerance"], *h["non_regression"].values()]:
        integer(n)


def check_parent(c):
    if c.state["accepted"] != c.config["base_sha"]:
        path = c.root/"candidates"/c.state["accepted"]/"decision.json"
        result = load(path)
        require(result.get("rule_version") == RULE_VERSION and result["decision"] == "ACCEPT",
                "REASSESS_PARENT", 8)


def check_saved(c):
    check_parent(c)
    h = c.state["hypothesis"]
    validate_hypothesis(h)
    require(identifier(h) == c.state["candidate_id"] == identifier(load(c.folder/"hypothesis.json"))
            and h["parent"] == c.state["accepted_hash"]
            and h["diff_sha256"] == c.state["candidate_diff_sha256"], "HYPOTHESIS_CHANGED", 8)


def proposal(h, patch, p, parent, files):
    validate_hypothesis(h)
    keys(patch, "file line before after")
    require(h["parent"] == parent and h["diff_sha256"] == identifier(patch), "PARENT_OR_DIFF")
    name, line = patch["file"], patch["line"]
    integer(line,1)
    require(name in FILES and line in p["allow"].get(name, []), "FORBIDDEN")
    before, after = patch["before"], patch["after"]
    for text in (before, after):
        require(type(text) is str and re.fullmatch(r"[ \tA-Za-z0-9_()+*=.,<>!&|%-]+;", text)
                and not re.search(r"usb|dfu|flash|nvic|tim(er)?\d|threshold|diag|protect|__|asm|volatile|/|\*/",
                                  text, re.I), "PROTECTED")
    lines = files[name].splitlines(keepends=True)
    require(before.strip() != after.strip() and line <= len(lines) and lines[line-1] == before+"\n","NO_CHANGE")
    lines[line-1] = after+"\n"
    return files | {name:"".join(lines)}


def propose(c, h, patch):
    c.guard()
    s = c.state
    require(s["state"] in ("CREATED","DECIDED","FAILED") and not s["stop_reason"]
            and s["remaining"]["trials"] and s["remaining"]["boots"], "NOT_READY",8)
    check_parent(c)
    parent = c.root/("baseline" if s["accepted"] == c.config["base_sha"] else "candidates/"+s["accepted"])
    files = proposal(h,patch,c.policy,s["accepted_hash"],load(parent/"files.json"))
    idea = identifier(h["hypothesis"].strip().casefold())
    require(idea not in s["hypotheses"] and identifier(patch) not in s["patches"], "REPEATED")
    cid = identifier(h)
    folder = c.root/"candidates"/cid
    folder.mkdir()
    for name,obj in (("files",files),("hypothesis",h),("diff",patch)):
        save(folder/(name+".json"),obj)
    c.record("PROPOSED", seal=list(folder.iterdir()), candidate_id=cid, hypothesis=h,
             candidate_diff_sha256=identifier(patch), measurements=[], decision=None, plan_id=None,
             hypotheses=s["hypotheses"]+[idea], patches=s["patches"]+[identifier(patch)],
             observations=[], session_id=None, execution_id=None, measurement_id=None, trial_id=None, measurement_ids=[])


def overlay(c):
    c.guard()
    require(fingerprint() == load(c.root/"baseline/source.json"), "SOURCE_CHANGED")
    return {name:text.encode() for name,text in load(c.folder/"files.json").items()}


def sanitizer(folder):
    work = folder/"sanitized"
    audit = Runner(folder,4)
    reuse.isolate(work,build.source(audit))
    run = Runner(folder,4,cwd=work)
    env = dict(os.environ, LIBHMK_NATIVE_SANITIZERS="1")
    run(sys.executable,"setup.py","-k",build.KB,env=env)
    log = run("pio","test",timeout=600,env=env)[1]
    require("succeeded" in log and "runtime error:" not in log and "ERROR: AddressSanitizer" not in log,
            "SANITIZER",4)
    native_log(log)
    return digest(log.encode())


def native_log(log):
    require(re.search(r"[1-9]\d* succeeded in",log) and
            all("Test requires enabled bottom-out collision detection" in line
                for line in log.splitlines() if "[SKIPPED]" in line), "NATIVE_TESTS",4)
