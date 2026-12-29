"""Portable acquisition evidence. Keep only typed fields, never command lines."""
import sys

from .common import require

ORDER = ["before.json", "snapshot.txt", "after.json", "phase.json"]
INVALID = {"COMMAND_ORDER", "COMMAND_FAILED", "COMMAND_TIMING", "SNAPSHOT_CONFLICT",
           "ACQUISITION_CONFLICT", "AMBIGUOUS_COMMAND", "ORIGINAL_INVALID", "CONDITIONS_CONFLICT"}
# Preserve diagnostics that may become unrepresentable after type filtering.
RETAINED = {"A3_RAW_CONFLICT", "A3_RAW_MISSING", "A3_SINGLE_EVENT_CONFLICT", "A3_WRAP_UNCERTAIN",
            "A3_MAX_BOUNDS", "A3_COUNT", "A3_MAX", "A3_SEQ", "A3_REMAINING", "A3_CONFLICT",
            "A3_OVER_CONFLICT", "PUBLICATION_TYPE", "GENERATION", "TIMING_CONFLICT", "FAULT_CONFLICT",
            "FAULT_CHANGED", "EVENT_GENERATION", "RAW_EVENT_CONFLICT", "PERIOD", "SNAPSHOT_ID",
            "VARIANT", "VERSION"}
CODES = INVALID | RETAINED | {"WAIT_SHORT", "WAIT_MISSING", "NO_COMMAND_HISTORY", "BAD_ARGV", "INVALID_JSON",
                   "MISSING_DIAGNOSTIC", "ORIGINAL_PARTIAL", "LEGACY_ARCHIVE", "SNAPSHOT_MISSING"}


def seconds(wait):
    if type(wait) in (int, float) and 0 <= wait <= sys.float_info.max:
        return wait


def wait_status(wait):
    if seconds(wait) is None:
        return "WAIT_MISSING"
    return "WAIT_SHORT" if wait < 30 else "OK"


def capture(operations, wait, snapshot):
    rows = []
    for start, label, status, log in operations:
        end = status.get("end")
        rows.append(dict(operation=label if label in ORDER else "unknown",
                         start_ns=start-operations[0][0],
                         end_ns=end-operations[0][0] if type(end) is int else None,
                         rc=status.get("rc") if type(status.get("rc")) is int else None,
                         log_present=bool(log.strip())))
    return dict(schema_version=1, operations=rows, wait_seconds=wait,
                wait_status=wait_status(wait), snapshot_match=snapshot)


def validate(data, wait, startup, issues):
    rows = data.get("operations", [])
    require(isinstance(rows, list) and all(isinstance(r, dict) and
            r.get("operation") in ORDER + ["unknown"] for r in rows), "INVALID_ACQUISITION", 2)
    if not rows:
        issues.append("NO_COMMAND_HISTORY")
    elif [r.get("operation") for r in rows] != ORDER:
        issues.append("COMMAND_ORDER")
    last = 0
    previous = None
    for i, row in enumerate(rows):
        start, end = row.get("start_ns"), row.get("end_ns")
        if (type(start) is not int or type(end) is not int or not last <= start <= end
                or start == previous or (i == 0 and start != 0)):
            issues.append("COMMAND_TIMING")
        else:
            last = end
            previous = start
        if type(row.get("rc")) is not int or row["rc"] != 0 or row.get("log_present") is not True:
            issues.append("COMMAND_FAILED")
    if data.get("snapshot_match") is not True:
        issues.append("SNAPSHOT_CONFLICT" if data.get("snapshot_match") is False else "SNAPSHOT_MISSING")
    if data.get("wait_seconds") != wait or data.get("wait_status") != wait_status(wait):
        issues.append("ACQUISITION_CONFLICT")
    if startup == "dfu_leave" and wait_status(wait) != "OK":
        issues.append(wait_status(wait))
    codes = data.get("issues", [])
    require(isinstance(codes, list) and all(isinstance(k, str) and k in CODES for k in codes),
            "INVALID_ACQUISITION", 2)
    issues.extend(codes)


def portable(record, summary):
    data = record["acquisition"]
    rows = []
    for r in data.get("operations", []):
        row = {}
        for key, bits in (("start_ns", 63), ("end_ns", 63), ("rc", 31)):
            n = r.get(key)
            row[key] = n if type(n) is int and -(2**bits) <= n < 2**bits else None
        row.update(operation=r.get("operation") if r.get("operation") in ORDER else "unknown",
                   log_present=r.get("log_present") is True)
        rows.append(row)
    match = data.get("snapshot_match")
    wait = seconds(record["wait_seconds"])
    return dict(schema_version=1, operations=rows, snapshot_match=match if type(match) is bool else None,
                wait_seconds=wait, wait_status=wait_status(wait), measurement_id=record["measurement_id"],
                measurement=summary["measurement"], issues=sorted(set(record["issues"]) & CODES))
