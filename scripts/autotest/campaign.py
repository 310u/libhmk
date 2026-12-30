"""Durable, append-only campaign ledger. Handoff is always a derived view."""
import fcntl
import json
import os
from pathlib import Path
import tempfile
import uuid
from contextlib import contextmanager

from .common import ROOT, Stop, digest, require, save
from .records import identifier


def unique(pairs):
    obj = dict(pairs)
    require(len(obj) == len(pairs), "DUPLICATE_KEY", 2)
    return obj


def invalid_constant(value):
    raise Stop("INVALID_NUMBER", 2)


def load(path):
    require(path.resolve() == path.absolute() and path.is_file(), "UNSAFE_INPUT")
    return json.loads(path.read_bytes(), object_pairs_hook=unique,
                      parse_constant=invalid_constant)


def sync(path):
    fd = os.open(path, os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def publish(path, value):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as f:
        f.write(json.dumps(value, sort_keys=True, allow_nan=False).encode())
        f.flush()
        os.fsync(f.fileno())
    os.replace(f.name, path)
    sync(path.parent)


def external(path):
    root = Path(path).absolute()
    require(root.resolve() == root and not root.is_relative_to(ROOT), "EXTERNAL_REQUIRED", 2)
    return root


def create(root, policy, base):
    external(root).mkdir(mode=0o700)
    sync(root.parent)
    for name in ("baseline", "candidates", "reports"):
        (root/name).mkdir()
    save(root/"policy.json", policy)
    save(root/"campaign.json", dict(schema_version=1, campaign_id=uuid.uuid4().hex,
         policy=identifier(policy), base_sha=base, root=str(root)))
    (root/"events.jsonl").touch(exist_ok=False)
    c = Campaign(root)
    c.record("CREATED", remaining=policy["limits"], accepted=base, candidate_id=None,
             used=[], failures=0, measurements=[], device_image=None, decision=None,
             stop_reason=None, plan_id=None, active=False)
    return c


class Campaign:
    def __init__(self, root):
        self.root = root
        self.config = load(root/"campaign.json")
        self.policy = load(root/"policy.json")
        require(self.config["schema_version"] == 1 and self.config["root"] == str(root)
                and self.config["policy"] == identifier(self.policy), "MANUAL_REVIEW", 8)
        self.state = {}
        self.seq = 0
        self.head = identifier(self.config)

    @property
    def folder(self):
        return self.root/"candidates"/self.state["candidate_id"]

    def verify(self):
        require((self.root/"events.jsonl").resolve() == self.root/"events.jsonl" and
                load(self.root/"policy.json") == self.policy and
                load(self.root/"campaign.json") == self.config, "POLICY_CHANGED", 8)
        for name, value in self.state["seals"].items():
            path = self.root/name
            require(path.resolve() == path and digest(path.read_bytes()) == value, "SEAL_CHANGED", 8)

    def record(self, stage, *, seal=(), **changes):
        seals = dict(self.state.get("seals", {}))
        for path in seal:
            key = str(path.relative_to(self.root))
            require(key not in seals and path.resolve() == path, "DUPLICATE_SEAL", 8)
            seals[key] = digest(path.read_bytes())
        self.state = self.state | changes | dict(state=stage, seals=seals)
        entry = dict(seq=self.seq+1, previous=self.head, data=self.state)
        with (self.root/"events.jsonl").open("a") as f:
            f.write(json.dumps(entry, sort_keys=True)+"\n")
            f.flush()
            os.fsync(f.fileno())
        self.head = identifier(entry)
        self.seq += 1
        save(self.root/f"checkpoint-{self.seq:06}.json", self.head)
        publish(self.root/"state.json", entry)
        publish(self.root/"handoff.json", self.view())

    def charge(self, kind, stage, token, **changes):
        remaining = self.state["remaining"].copy()
        key = kind+":"+token
        require(key not in self.state["used"], "DUPLICATE", 8)
        require(remaining[kind] > 0, "BUDGET", 8)
        remaining[kind] -= 1
        self.record(stage, remaining=remaining, used=self.state["used"]+[key], **changes)

    def guard(self):
        require(not (self.root/"STOP").exists(), "STOP_REQUESTED", 8)
        self.verify()

    def view(self):
        s = self.state
        result = {k:v for k,v in s.items() if k not in ("used", "seals")}
        for key in ("session_id","execution_id","candidate_diff_sha256","hypothesis","last_success",
                    "last_failure","recovery_image","accepted_hash","baseline_hash"):
            result.setdefault(key,None)
        result.update(last_trial=s.get("trial_id"),measurement_ids=s.get("measurement_ids",[]),
                      observations=s.get("observations",[]),usb_state="UNCONFIRMED",
                      recovery_action="HUMAN_VERIFY_ONLY",approval_required=True)
        result.update(self.config)
        result.pop("root")
        result.update({"remaining_"+k:v for k,v in s["remaining"].items()})
        if (self.root/"STOP").exists() and s["state"] != "MANUAL_REVIEW":
            result.update(stop_reason="STOP_REQUESTED", state="STOPPED")
        action = {"CREATED":"PROPOSE", "PROPOSED":"PREPARE", "PLANNED":"HUMAN_REVIEW",
                  "ANALYZED":"EVALUATE", "DECIDED":"PROPOSE", "STOPPED":"REVIEW_STOP"}.get(
                      result["state"], "MANUAL_REVIEW")
        exhausted = not min(s["remaining"]["trials"],s["remaining"]["boots"])
        if s["stop_reason"] or s["active"] or (exhausted and action=="PROPOSE"):
            action = "HUMAN_REVIEW"
        planned = (s.get("hypothesis") or {}).get("boots",0)
        started = len(s.get("measurement_ids",[]))
        if s.get("measurement_id") and s["measurement_id"] not in s.get("measurement_ids",[]):
            started += 1
        result.update(next_actions=[action], artifact_refs=sorted(s["seals"]),
                      counts=dict(requested=planned,started=started,completed=len(s["measurements"]),
                                  invalid=sum(m["measurement"]!="VALID" for m in s["measurements"]),
                                  unperformed=max(0,planned-started)))
        return result


    def shared(self):
        view = self.view()
        return {key:view[key] for key in ("schema_version","campaign_id","candidate_id","plan_id",
                "decision","remaining","state","next_actions","measurement_ids","base_sha")}


@contextmanager
def locked(root):
    root = external(root)
    config = root/"campaign.json"
    require(config.is_file() and config.resolve()==config, "MANUAL_REVIEW",8)
    with config.open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            c = Campaign(root)
            path = root/"events.jsonl"
            require(path.resolve() == path, "LEDGER")
            for line in path.read_text().splitlines():
                entry = json.loads(line, object_pairs_hook=unique)
                require(entry["seq"] == c.seq+1 and entry["previous"] == c.head, "LEDGER")
                c.seq += 1
                c.head = identifier(entry)
                c.state = entry["data"]
            require(len(list(root.glob("checkpoint-*.json"))) == c.seq and
                    load(root/f"checkpoint-{c.seq:06}.json") == c.head,"LEDGER")
            require(c.seq and identifier(load(root/"state.json")) == c.head, "LEDGER")
            c.verify()
        except (ValueError, KeyError, Stop, TypeError, OSError, AttributeError) as exc:
            raise Stop("MANUAL_REVIEW", 8) from exc
        if c.state["active"]:
            c.record("MANUAL_REVIEW", active=False, stop_reason="INTERRUPTED")
        yield c
