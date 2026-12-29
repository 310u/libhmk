import statistics
from .records import identifier


def stats(values):
    series = [x for x in values if x is not None]
    return dict(count=len(series), missing=len(values)-len(series),
                min=min(series, default=None), max=max(series, default=None),
                mean=statistics.mean(series) if series else None,
                median=statistics.median(series) if series else None,
                sample_sd=statistics.stdev(series) if len(series)>1 else None)


def row(s):
    prev, primary, config = s["previous"], s["primary"], s["c1_config"]
    paths = s["paths"]
    conditions = {k: s.get(k) for k in ("body_sha256", "variant", "build_kind", "build_fingerprint", "startup",
                                        "version", "port", "conditions")}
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


def compare(summaries, change=None):
    groups, rows, duplicates = {}, {}, []
    for summary in summaries:
        r = row(summary)
        if r["id"] in rows:
            duplicates.append(r["id"])
            continue
        rows[r["id"]] = r
        base = next(iter(rows.values()))
        r["differences"] = [k for k, v in r["conditions"].items() if base["conditions"].get(k) != v]
        r["delta"] = {}
        for k, value in r["values"].items():
            ref = base["values"].get(k)
            diff = value-ref if value is not None and ref is not None else None
            r["delta"][k] = dict(absolute=diff, relative=diff/ref if ref and diff is not None else None)
        if r["measurement"] != "VALID" or not r["session_id"] or not r["conditions"]["body_sha256"]:
            r["excluded"] = "CHECK_PROVENANCE_OR_MEASUREMENT"
            continue
        groups.setdefault(identifier(r["conditions"]), []).append(r)
    return dict(baseline=base["id"], rows=list(rows.values()), duplicates=duplicates, change=change,
                scope="trial_values_and_trial_maxima", groups=[
                    dict(conditions=g[0]["conditions"], all=aggregate(g),
                         candidates=aggregate([r for r in g if r["id"] != base["id"]]),
                         reference_only=bool(g[0]["differences"] or
                                             "unknown" in str(g[0]["conditions"]) or
                                             any(r["performance"] != "PASS" for r in g)))
                    for g in groups.values()])


def markdown(comparison):
    lines = ["| Measurement | Variant | Written | Core | Capture | Inclusive | Interval | Primary | Performance |",
             "|---|---|---|---:|---:|---:|---:|---:|---|"]
    for r in comparison["rows"]:
        vals = [r["id"][:12], r["conditions"]["variant"], r["written"]]
        vals += [r["values"][k] for k in ("core_cycles", "capture_cycles", "inclusive_cycles",
                                           "next_entry_interval", "primary")]
        lines.append("| "+" | ".join(str(x) if x is not None else "—" for x in vals+[r["performance"]])+" |")
    return "\n".join(lines)+"\n"
