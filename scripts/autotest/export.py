import json
import re
import zipfile

from .acquisition import portable
from .common import digest
from .compare import compare


def handoff(summary, remaining):
    keys = ("session_id", "execution_id", "measurement_id", "trial_id", "variant", "sha256",
            "body_sha256", "startup", "conditions", "delivery", "measurement", "performance",
            "evidence", "reason_codes", "unobserved", "verification")
    return dict(schema_version=1, **{k:summary.get(k) for k in keys}, remaining=remaining,
                stop_reason=summary["reason_codes"], next_actions=["REVIEW"])


def clean(data):
    if isinstance(data, dict):
        return {k:clean(v) for k,v in data.items() if re.fullmatch(r"[A-Za-z0-9_.]+", k)
                and not re.search("secret|token|password|argv|credential|environment|authorization", k, re.I)}
    if isinstance(data, list):
        return [clean(x) for x in data]
    if isinstance(data, str) and not re.fullmatch(r"[a-zA-Z0-9_.-]{1,128}", data):
        return None
    return data


def share(path, record, summary, remaining):
    if summary["verification"] == "verified":
        summary = dict(summary, verification="recorded_only")
    meta = {k:summary.get(k) for k in ("session_id", "execution_id", "measurement_id", "trial_id",
            "sha256", "body_sha256", "port", "written", "delivery", "startup", "variant", "conditions",
            "build_kind", "build_fingerprint", "wait_seconds")}
    meta.update(exported=True, acquisition_version=1)
    data = {"phase.json": {k:v for k,v in record["phase"].items()
                           if k in ("info", "record", "diag1", "b13", "ext", "retry")}}
    for name in ("before", "after"):
        data[name+".json"] = {k:v for k,v in record[name].items()
                              if k in ("schema", "state", "state_code", "fault_detected", "record_id",
                                       "record_version", "secondary_fault_count", "current_reset_id",
                                       "current_adc_start_path", "record", "extension")}
    data.update({"acquisition.json":portable(record, summary), "measurement.json":meta, "summary.json":summary,
                 "comparison.json":compare([summary]), "handoff.json":handoff(summary, remaining)})
    files = {name:json.dumps(clean(value), sort_keys=True, allow_nan=False).encode()
             for name,value in data.items()}
    files["snapshot.txt"] = "".join(f"{k}: {v}\n" for k,v in clean(record["snapshot"]).items()).encode()
    files["hashes.json"] = json.dumps({k:digest(v) for k,v in files.items()}).encode()
    with zipfile.ZipFile(path, "x", zipfile.ZIP_DEFLATED) as z:
        for name, value in files.items():
            z.writestr(name, value)
