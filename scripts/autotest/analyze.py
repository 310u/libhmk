"""Diag1 v6. Missing evidence never contributes a measured zero."""
from scripts.scan_rate_diag import (MUX_FAULT_REASON_NAMES, MUX_FAULT_DETAIL_NAMES,
                                    MUX_PHASE_REJECT_REASON_NAMES)

ROUTES = ("startup_ht", "restart_ht", "normal_fast_no", "normal_detailed")


def delta32(start, end):
    if all(type(x) is int and 0 <= x < 2**32 for x in (start, end)):
        delta = (end-start) % 2**32
        if delta < 2**31:
            return delta


def group(data, prefix):
    return {k[len(prefix):]: v for k, v in data.items() if k.startswith(prefix)}


def analyze(record):
    record = dict(record, delivery_errors=list(record["delivery_errors"]))
    out = {k: v for k, v in record.items() if k not in ("phase", "before", "after", "issues")}
    phase, snap = record["phase"], record["snapshot"]
    before, after = record["before"], record["after"]
    diag = phase.get("diag1", {})
    info, d = diag.get("info", {}), diag.get("record", {})
    r = phase.get("record", {})
    config = d.get("c1_config") or {}
    post = d.get("diag1_post_a2") or {}
    retry = phase.get("retry", {}).get("record", {})
    events = d.get("diag1_events") or {}
    paths = d.get("diag1_paths") or {}
    deferred = d.get("diag1_deferred") or {}
    issues = list(record["issues"])
    invalid, violations, evidence = [], [], []
    reset = info.get("reset_id")
    enabled = post.get("enabled")
    variant = ("on" if enabled else "off") if type(enabled) is bool else None
    if info.get("version") != 6 or d.get("version") != 6 or not variant:
        invalid.append("VERSION")
    if record["variant"] and variant != record["variant"]:
        invalid.append("VARIANT")
    if "VERSION" in invalid or "VARIANT" in invalid:
        if out["delivery"].startswith("PASS"):
            out["delivery"] = "FAIL"
            out["delivery_errors"].append("VERSION")
    for src in [d, config, snap, *(x.get("info", {}) for x in phase.values() if isinstance(x, dict))]:
        if src.get("reset_id", reset) != reset:
            invalid.append("GENERATION")
    if reset is None or config.get("valid") != 1 or diag.get("status") != "ok":
        issues.append("INCOMPLETE_PHASE")
    for name in ("retry", "ext", "b13", "diag1"):
        for section in ("info", "record"):
            part = phase.get(name, {}).get(section, {})
            if part.get("snapshot_id", info.get("snapshot_id")) != info.get("snapshot_id"):
                invalid.append("SNAPSHOT_ID")
    for fault in (before, after):
        if fault.get("current_reset_id", reset) != reset:
            invalid.append("GENERATION")
    transition = "unchanged"
    if before.get("state") != after.get("state") or before.get("record_id") != after.get("record_id"):
        transition = "changed"
        issues.append("FAULT_TRANSITION")
    first = after if after.get("state") == "VALID" else before
    fields = (first.get("record") or {}).get("fields", {})
    if first.get("state") == "VALID":
        for key, diag_key in (("fault_reason", "old_fault_reason"), ("detail_reason", "old_detail_reason"),
                              ("fail_mask", "old_fail_mask"), ("uptime_ms", "uptime_ms"),
                              ("expected_boundary", "boundary"), ("reset_id_at_fault", "reset_id")):
            if fields.get(key) is None or d.get("first_fault_"+diag_key) is None:
                issues.append("FAULT_INCOMPLETE")
            elif fields[key] != d["first_fault_"+diag_key]:
                invalid.append("FAULT_CONFLICT")
            if transition == "unchanged" and (before.get("record") or {}).get("fields", {}).get(key) != fields.get(key):
                invalid.append("FAULT_CHANGED")
    n, hclk, timer, adc = (config.get(k) for k in ("period_n", "hclk_hz", "tmr2_hz", "adc_hz"))
    period = None
    if all(type(x) is int and x > 0 for x in (n, hclk, timer, adc)):
        period, rem = divmod(n*8*hclk, timer)
        if rem or hclk % adc or period != post.get("period_cycles"):
            invalid.append("PERIOD")
    else:
        issues.append("CLOCK_MISSING")

    def limit(key, value, maximum, seq=None, unit="cycles", source="phase.json"):
        if type(value) is not int or value < 0:
            issues.append("MISSING_"+key)
            return
        evidence.append(dict(file=source, key=key, value=value, threshold=maximum, unit=unit, seq=seq))
        if value > maximum:
            violations.append(key)

    limit("fallback_count", snap.get("fallback_count"), 0, unit="count", source="snapshot.txt")
    if first.get("state") == "VALID":
        violations.append("FIRST_FAULT")
    if r.get("current_adc_start_path") in (1, 2) or d.get("c1_active") == 0:
        violations.append("C0_FALLBACK")
    elif r.get("current_adc_start_path") != 3 or d.get("c1_active") != 1:
        issues.append("PATH_UNKNOWN")
    if r.get("published_since_restart") != 1 and d.get("c1_active") == 1:
        issues.append("PUBLICATION_NOT_CONFIRMED")
    if not snap.get("published_generations") or not sum((paths.get(k) or {}).get("count") or 0
                                                       for k in ROUTES[2:]):
        issues.append("NO_PUBLICATION")
    if not deferred.get("complete") or any(deferred.get(k) != 0 for k in
                                           ("pending_count", "dropped_count", "unprocessed_count")):
        issues.append("DEFERRED_INCOMPLETE")
    unobserved = []
    for name in ROUTES:
        path = paths.get(name) or {}
        if not path.get("count"):
            unobserved.append(name)
            if name == "startup_ht" or path.get("count") is None:
                issues.append("PATH_MISSING")
            continue
        prefix = "diag1.record.diag1_paths."+name+"."
        for metric, maximum in (("inclusive", 13500), ("capture", 2000)):
            limit(prefix+"max_"+metric+"_cycles", path.get("max_"+metric+"_cycles"),
                  maximum, path.get("max_"+metric+"_seq"))
            if path.get(metric+"_valid_count") != path["count"]:
                issues.append("TIMING_INCOMPLETE")
        limit(prefix+"over_period_count", path.get("over_period_count"), 0, unit="count")
        if enabled:
            a3 = post.get("paths", {}).get(name) or {}
            limit("diag1.record.diag1_post_a2.paths."+name+".over_period_count",
                  a3.get("over_period_count"), 0, unit="count")
            if a3.get("count") != path["count"] or a3.get("missing_count") or a3.get("invalid_count"):
                issues.append("A3_MISSING")
    relation = d.get("diag1_primary_relation") or {}
    prev = dict(events.get("normal_before_primary") or {})
    primary = events.get("primary_fault") or {}
    for event in (prev, primary, events.get("startup_ht"), events.get("restart_ht")):
        if not event:
            continue
        values = [event.get(k+"_cycles") for k in ("core", "post_core", "capture", "inclusive")]
        if any(type(x) is not int or x < 0 for x in values):
            issues.append("TIMING_MISSING")
        elif values[0]+values[1] != values[3] or values[2] > values[1]:
            invalid.append("TIMING_CONFLICT")
        elif event is prev:
            prev["other_post_cycles"] = values[1]-values[2]
    if first.get("state") == "VALID" and not primary:
        issues.append("NO_PRIMARY_EVENT")
    if primary or prev:
        if (relation.get("state") != "immediate" or relation.get("generation_change") is not False
                or relation.get("intervening_count") != 0 or not relation.get("previous_timing_valid")):
            issues.append("NO_IMMEDIATE_EVENT")
            prev = {}
        elif (any(prev.get(k) is None or prev[k] != relation.get("previous_"+k)
                  for k in ("reset_id", "start_serial", "adc_seq", "path"))
              or any(prev.get(k) != primary.get(k) or prev.get(k) != config.get(k)
                     for k in ("reset_id", "start_serial"))
              or delta32(prev.get("adc_seq"), primary.get("adc_seq")) != 1
              or delta32(prev.get("entry_cycle"), primary.get("entry_cycle")) != prev.get("next_entry_interval")
              or primary.get("adc_seq") != d.get("first_fault_adc_seq")):
            invalid.append("EVENT_GENERATION")
            prev = {}
    if prev:
        raw = group(d, "event_normal_before_primary_")
        if any(raw.get(k) != prev.get(k) for k in ("adc_seq", "start_serial", "reset_id", "entry_cycle",
                                                     "core_cycles", "capture_cycles", "inclusive_cycles")):
            invalid.append("RAW_EVENT_CONFLICT")
            prev = {}
    if enabled and prev:
        route = post.get("paths", {}).get(prev["path"]) or {}
        for key in ("max_entry_to_a3", "max_inclusive"):
            item = route.get(key) or {}
            if all(item.get(k) == prev[k] for k in ("reset_id", "start_serial", "adc_seq")):
                if not all(type(item.get(k)) is int for k in ("inclusive_cycles", "entry_to_a3_cycles", "post_a2_cycles")):
                    issues.append("A3_MISSING")
                    break
                if (item.get("inclusive_cycles") != prev.get("inclusive_cycles")
                        or item.get("entry_to_a3_cycles") != prev["inclusive_cycles"]+item["post_a2_cycles"]):
                    invalid.append("A3_CONFLICT")
                    break
                prev.update(post_a2_cycles=item["post_a2_cycles"], entry_to_a3_cycles=item["entry_to_a3_cycles"],
                            interval_minus_a3=prev["next_entry_interval"]-item["entry_to_a3_cycles"],
                            a3_minus_period=item["entry_to_a3_cycles"]-period if period else None)
                break
        else:
            issues.append("A3_EVENT_UNOBSERVED")
    if "COMMAND_FAILED" in issues or "COMMAND_ORDER" in issues or "SNAPSHOT_CONFLICT" in issues:
        invalid.append("ACQUISITION")
    if record["startup"] != "dfu_leave":
        issues.append("STARTUP_REFERENCE")
    if not record.get("conditions"):
        out["conditions"] = {"cable": "unknown", "rgb": "unknown", "idle": "unknown", "hmkconf": "unknown"}
    for key, value, source in (("diag1.info.version", info.get("version"), "phase.json"),
                               ("record.current_adc_start_path", r.get("current_adc_start_path"), "phase.json"),
                               ("diag1.record.c1_active", d.get("c1_active"), "phase.json"),
                               ("record.fields.fail_mask", fields.get("fail_mask"), "after.json"),
                               ("delivery", out["delivery"], "result.json")):
        evidence.append(dict(file=source, key=key, value=value, seq=None, threshold=None, unit=None))
    out.update(variant=variant, version=info.get("version"), period_cycles=period,
               c1_config=config, current_config=d.get("current_config"), paths=paths, unobserved=unobserved,
               current_path=r.get("current_adc_start_path"), c1_active=d.get("c1_active"),
               previous=prev, primary=primary, events=events, post_a2=post, deferred=deferred,
               retry=retry, deadline_ticks=n-1 if n else None, fault_transition=transition,
               fault=fields, reason=MUX_FAULT_REASON_NAMES.get(fields.get("fault_reason")),
               detail=MUX_FAULT_DETAIL_NAMES.get(fields.get("detail_reason")),
               route_counts={k:v for k,v in d.items() if k.startswith("adc_route_")},
               retry_over_period=d.get("adc_retry_inclusive_over_period_count"),
               entry_gpio_max=r.get("max_entry_to_first_gpio_cycles"),
               secondary_history=[before.get("secondary_fault_count"), after.get("secondary_fault_count")],
               first_mismatch=group(r, "first_mismatch_"), first_phase_fault=group(r, "first_phase_fault_"),
               rejection=MUX_PHASE_REJECT_REASON_NAMES.get(r.get("first_mismatch_new_reject_reason")),
               first_fault={k:v for k,v in group(d, "first_fault_").items() if v is not None},
               secondary=after.get("secondary_fault_count"), usb_c1=d.get("usb_c1_total_count"),
               usb_overlap=d.get("adc_isr_with_usb"), usb_unknown=d.get("adc_isr_unknown"),
               inclusive_over_period=d.get("adc_inclusive_over_period_count"),
               measurement="INVALID" if invalid else "PARTIAL" if issues else "VALID",
               performance="INCONCLUSIVE" if invalid else "FAIL" if violations else "INCONCLUSIVE" if issues else "PASS",
               reason_codes=dict(delivery=out["delivery_errors"], measurement=sorted(set(invalid+issues)),
                                 performance=violations), evidence=evidence, return_margin="unmeasured")
    return out
