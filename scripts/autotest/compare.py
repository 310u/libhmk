import re
import statistics
from .conditions import normalize
from .records import identifier


def stats(values):
    series = [x for x in values if x is not None]
    return dict(count=len(series), missing=len(values)-len(series),
                min=min(series, default=None), max=max(series, default=None),
                mean=statistics.mean(series) if series else None,
                median=statistics.median(series) if series else None,
                sample_sd=statistics.stdev(series) if len(series)>1 else None)


def hash_value(value):
    if isinstance(value, str) and re.fullmatch(r"[0-9a-fA-F]{64}", value):
        return value.lower()


def row(s):
    prev, primary, config = s["previous"], s["primary"], s["c1_config"]
    paths = s["paths"]
    conditions = {k: s.get(k) for k in ("body_sha256", "variant", "build_kind", "build_fingerprint", "startup",
                                        "version", "port", "conditions")}
    for key in ("body_sha256", "build_fingerprint"):
        conditions[key] = hash_value(conditions[key])
    conditions["conditions"] = normalize(s.get("conditions", {}))
    conditions.update({k: config.get(k) for k in ("hclk_hz", "adc_hz", "tmr2_hz", "period_n",
                                                  "compare_k", "requested_delay_us")})
    conditions.update(path=prev.get("path"), retry=s["retry"].get("requested"),
                      delay=s["snapshot"].get("requested_delay_us"))
    values = {k: prev.get(k) for k in ("core_cycles", "capture_cycles", "inclusive_cycles",
                                      "next_entry_interval", "post_a2_cycles", "entry_to_a3_cycles")}
    values.update(ht=(paths.get("startup_ht") or {}).get("max_inclusive_cycles"),
                  primary=primary.get("inclusive_cycles"), usb=s["usb_c1"],
                  publications=s["snapshot"].get("published_generations"))
    maxima = {}
    for name, path in paths.items():
        if path:
            values[name+"_max"] = path.get("max_inclusive_cycles")
            maxima[name+"_max"] = path.get("max_inclusive_seq")
    return dict(id=s["measurement_id"], session_id=s["session_id"], trial_id=s["trial_id"],
                written=s["written"], conditions=conditions, values=values, maximum_seq=maxima,
                previous_seq=prev.get("adc_seq"), primary_seq=primary.get("adc_seq"),
                delivery=s["delivery"], measurement=s["measurement"], performance=s["performance"])


def aggregate(rows):
    return dict(ids=[r["id"] for r in rows], trials=len(rows),
                failure_rate=dict(numerator=sum(r["performance"] == "FAIL" for r in rows),
                                  denominator=len(rows)),
                failures=sum(r["performance"] == "FAIL" for r in rows),
                stats={k: stats([r["values"].get(k) for r in rows])
                       for k in sorted({key for r in rows for key in r["values"]})})


def exclusion(r):
    if r["measurement"] != "VALID":
        return r["measurement"]
    for key in ("body_sha256", "build_fingerprint"):
        if r["conditions"][key] is None:
            return "INVALID_"+key.upper()
    if not all((r["id"], r["session_id"], r["trial_id"])):
        return "PROVENANCE"
    if r["delivery"] not in ("PASS", "PASS_WITH_WARNING"):
        return "DELIVERY"


def parameters(r):
    values = dict(r["conditions"])
    values.update(values.pop("conditions"))
    return values


def compare(summaries, change=None):
    groups, rows, duplicates = {}, {}, []
    base = row(summaries[0])
    blocked = exclusion(base)
    reference = parameters(base)
    for summary in summaries:
        r = row(summary)
        if r["id"] in rows:
            duplicates.append(r["id"])
            continue
        rows[r["id"]] = r
        values = parameters(r)
        r["differences"] = [k for k, v in values.items() if reference[k] != v]
        reasons = ["BASELINE_"+blocked] if blocked else []
        excluded = exclusion(r)
        if excluded:
            r["excluded"] = excluded
            reasons.append("EXCLUDED_"+excluded)
        reasons.extend("DIFFERENT_"+k for k in r["differences"])
        for k, v in values.items():
            if k == "path" and v is None and reference[k] is None:
                continue  # no preceding fault event in either normal boot
            if v in (None, "unknown") or reference[k] in (None, "unknown"):
                reasons.append("UNKNOWN_"+k)
        if base["performance"] != "PASS" or r["performance"] != "PASS":
            reasons.append("PERFORMANCE_REFERENCE")
        r.update(reference_only=bool(reasons), reasons=reasons, delta={})
        for k, value in r["values"].items():
            ref = base["values"].get(k)
            diff = None if blocked or excluded or value is None or ref is None else value-ref
            r["delta"][k] = dict(absolute=diff, relative=diff/ref if ref and diff is not None else None)
        if not excluded:
            groups.setdefault(identifier(r["conditions"]), []).append(r)
    output = []
    for group in groups.values():
        reasons = sorted({code for r in group for code in r["reasons"]})
        output.append(dict(conditions=group[0]["conditions"], all=aggregate(group),
                           candidates=aggregate([r for r in group if r["id"] != base["id"]]),
                           reference_only=bool(reasons), reasons=reasons))
    return dict(baseline=base["id"], baseline_valid=not blocked, baseline_reason=blocked,
                rows=list(rows.values()), duplicates=duplicates, change=change,
                scope="trial_values_and_trial_maxima", groups=output)


def markdown(comparison):
    lines = [f"Baseline {comparison['baseline']} ({comparison['baseline_reason'] or 'VALID'})",
             f"Change {comparison['change'] or '—'}", f"Duplicates {comparison['duplicates']}", "",
             "| Measurement | Variant | Written | Core | Capture | Inclusive | Interval | Primary | Performance | Comparison |",
             "|---|---|---|---:|---:|---:|---:|---:|---|---|"]
    for r in comparison["rows"]:
        vals = [r["id"], r["conditions"]["variant"], r["written"]]
        vals += [r["values"][k] for k in ("core_cycles", "capture_cycles", "inclusive_cycles",
                                           "next_entry_interval", "primary")]
        vals += [r["performance"], ", ".join(r["reasons"]) or "COMPARABLE"]
        lines.append("| "+" | ".join(str(x) if x is not None else "—" for x in vals)+" |")
    for r in comparison["rows"]:
        lines.append("\n- "+r["id"]+" "+" ".join(f"{k}={v}" for k,v in parameters(r).items()))
    return "\n".join(lines)+"\n"
