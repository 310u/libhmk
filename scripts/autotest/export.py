import json
import re
import zipfile

from scripts.scan_rate_diag import MUX_SNAPSHOT_FIELDS
from .acquisition import CODES, RETAINED, portable, seconds, validate
from .analyze import analyze
from .conditions import normalize
from .projection import FAULT, PHASE, boolean, enum, project
from .records import DELIVERY_CODES
from .v6 import uint
from .common import digest, require
from .compare import compare, hash_value


def handoff(summary, remaining):
    keys = ("session_id", "execution_id", "measurement_id", "trial_id", "variant", "sha256",
            "body_sha256", "startup", "conditions", "delivery", "measurement", "performance",
            "evidence", "reason_codes", "unobserved", "verification")
    return dict(schema_version=1, **{k:summary.get(k) for k in keys}, remaining=remaining,
                stop_reason=summary["reason_codes"], next_actions=["REVIEW"])


def anonymous(value):
    if isinstance(value, str) and re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_-]{0,31}|[a-fA-F0-9]{64}", value):
        return value


def share(path, record, summary, remaining):
    # Derive all secondary documents from the typed copy. No free-form
    # evidence, comparison rows or exception text are copied from the caller.
    meta = project(record, {
        "trial_id": uint, "port": enum("1-4"), "written": boolean,
        "delivery": enum("PASS", "PASS_WITH_WARNING", "FAIL", "UNKNOWN", "NOT_APPLICABLE"),
        "startup": enum("dfu_leave", "already_running", "unknown"), "variant": enum("on", "off"),
        "build_kind": enum("local", "ci", "unknown"),
    })
    for key in ("session_id", "execution_id", "measurement_id"):
        meta[key] = anonymous(record.get(key))
    require(meta["measurement_id"], "INVALID_MEASUREMENT_ID", 2)
    for key in ("sha256", "body_sha256", "build_fingerprint"):
        meta[key] = hash_value(record.get(key))
    meta.update(exported=True, acquisition_version=1, conditions=normalize(record.get("conditions", {})),
                wait_seconds=seconds(record.get("wait_seconds")))
    meta["delivery"] = meta.get("delivery") or "UNKNOWN"
    meta["startup"] = meta.get("startup") or "unknown"
    snapshot = {k: record["snapshot"][k] for k in MUX_SNAPSHOT_FIELDS if uint(record["snapshot"].get(k))}
    diagnostics = dict(phase=project(record["phase"], PHASE), before=project(record["before"], FAULT),
                       after=project(record["after"], FAULT))
    issues = sorted(set(record["issues"]) & CODES)
    errors = sorted(set(record["delivery_errors"]) & DELIVERY_CODES)
    clean = dict(**diagnostics, **meta, snapshot=snapshot, issues=issues, delivery_errors=errors,
                 verification="recorded_only" if meta["delivery"].startswith("PASS") else "unknown")
    history = portable(record, summary)
    history["measurement_id"] = meta["measurement_id"]
    validate(history, meta["wait_seconds"], meta["startup"], issues)
    clean["acquisition"] = history
    safe = analyze(clean)
    lost = (set(summary["reason_codes"]["measurement"]) & RETAINED) - set(safe["reason_codes"]["measurement"])
    issues.extend(sorted(lost))
    if summary["measurement"] == "INVALID" and safe["measurement"] != "INVALID":
        issues.append("ORIGINAL_INVALID")
    if summary["measurement"] == "PARTIAL" and safe["measurement"] == "VALID":
        issues.append("ORIGINAL_PARTIAL")
    safe = analyze(clean)
    history.update(measurement=safe["measurement"], issues=sorted(set(issues) & CODES))
    data = {k+".json": v for k, v in diagnostics.items()}
    data.update({"acquisition.json": history, "measurement.json": meta, "summary.json": safe,
                 "comparison.json": compare([safe]),
                 "handoff.json": handoff(safe, project(remaining, {"writes": uint, "trials": uint}))})
    files = {name: json.dumps(value, sort_keys=True, allow_nan=False).encode() for name, value in data.items()}
    files["snapshot.txt"] = "".join(f"{k}: {v}\n" for k, v in snapshot.items()).encode()
    files["hashes.json"] = json.dumps({k:digest(v) for k,v in files.items()}).encode()
    with zipfile.ZipFile(path, "x", zipfile.ZIP_DEFLATED) as z:
        for name, value in files.items():
            z.writestr(name, value)
