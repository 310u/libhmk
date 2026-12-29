"""Cross-check retained Diag1 v6 maxima without reconstructing an ISR."""
from scripts.scan_rate_diag import MUX_DIAG1_PATH_NAMES, MUX_DIAG1_POST_RECORD_NAMES

AGG = ("count", "invalid_count", "missing_count", "over_period_count",
       "max_post_a2_cycles", "max_post_a2_seq", "max_entry_to_a3_cycles", "max_entry_to_a3_seq")
DETAIL = ("reset_id", "start_serial", "adc_seq", "inclusive_cycles", "post_a2_cycles",
          "entry_to_a3_cycles", "remaining_cycles", "next_entry_interval")
MOD = 1 << 32


def uint(value):
    return type(value) is int and 0 <= value < MOD


def evidence_row(code, key, value, expected, seq=None):
    unit = "cycles" if key.endswith(("cycles", "interval")) else "count" if key.endswith("count") else None
    return dict(file="phase.json", key="diag1.record."+key, reason=code, unit=unit,
                value=value if type(value) is int else None,
                threshold=expected if type(expected) is int else None, seq=seq if uint(seq) else None)


def check_raw(d, issues, invalid, evidence):
    # Compact legacy fixtures contain no wire fields or framing at all.
    if not any(k.startswith(("post_a2_", "path_", "valid_mask_")) or k in ("byte_length", "diag1_version")
               for k in d):
        return
    post = d.get("diag1_post_a2") or {}
    enabled = post.get("enabled")

    def pair(key, obj, field, seq=None, *, masked=False, flag=False, signed=False):
        raw = d.get(key)
        other = obj.get(field)
        missing = key not in d or (not masked and field not in obj)
        if missing:
            code = "A3_RAW_MISSING"
            issues.append(code)
        else:
            if flag and type(other) is bool:
                other = int(other)
            if signed and uint(raw) and raw >= MOD//2:
                raw -= MOD
            if raw is None and other is None:
                return
            if (type(raw) is int and type(other) is int and uint(d[key]) and raw == other
                    and (not flag or type(obj.get(field)) is bool)):
                return
            code = "A3_RAW_CONFLICT"
            invalid.append(code)
        evidence.append(evidence_row(code, key, raw, other, seq))

    pair("post_a2_enabled", post, "enabled", flag=True)
    for name in MUX_DIAG1_PATH_NAMES:
        path = (d.get("diag1_paths") or {}).get(name) or {}
        for key in ("max_inclusive_cycles", "max_inclusive_seq"):
            pair("path_"+name+"_"+key, path, key, path.get("max_inclusive_seq"))
        prefix = "post_a2_"+name+"_"
        routes = post.get("paths") or {}
        route = routes.get(name) or {}
        if name not in routes:
            issues.append("A3_RAW_MISSING")
        if enabled is False and routes.get(name) is not None:
            invalid.append("A3_RAW_CONFLICT")
        for key in AGG:
            pair(prefix+key, route, key, route.get(key.removesuffix("_cycles").removesuffix("_seq")+"_seq"),
                 masked=enabled is False)
        for kind in MUX_DIAG1_POST_RECORD_NAMES:
            item = route.get(kind)
            stem = prefix+kind+"_"
            if enabled and kind not in route:
                issues.append("A3_RAW_MISSING")
                continue
            if item is not None and not isinstance(item, dict):
                invalid.append("A3_RAW_CONFLICT")
                continue
            seq = (item or {}).get("adc_seq")
            pair(stem+"valid", {"valid": 1 if item is not None else None}, "valid", seq)
            for key in DETAIL:
                pair(stem+key, item or {}, key, seq, masked=item is None, signed=key == "remaining_cycles")


def check_maxima(name, path, route, d, issues, invalid, evidence):
    prefix = "diag1_post_a2.paths."+name+"."
    maximum = route.get("max_entry_to_a3_cycles")
    complete = (route.get("missing_count") == route.get("invalid_count") == 0
                and route.get("count") == path.get("count"))
    for key, value in (("max_post_a2", route.get("max_post_a2_cycles")),
                       ("max_inclusive", path.get("max_inclusive_cycles") if complete else None)):
        if uint(value) and uint(maximum) and value > maximum:
            invalid.append("A3_MAX_BOUNDS")
            source = path if key == "max_inclusive" else route
            root = "diag1_paths."+name+"." if source is path else prefix
            evidence.append(evidence_row("A3_MAX_BOUNDS", root+key+"_cycles", value, maximum,
                                         source.get(key+"_seq")))
    if not complete or route.get("count") != 1:
        return
    a, b = (route.get(k) for k in ("max_inclusive", "max_entry_to_a3"))
    if not isinstance(a, dict) or not isinstance(b, dict):
        return
    # An ISR total smaller than the sum of retained counters signals rollover.
    paths = d["diag1_paths"]
    counts = [(paths.get(k) or {}).get("count") for k in MUX_DIAG1_PATH_NAMES]
    retained = sum(x for x in counts if uint(x))
    total = d.get("adc_isr_count")
    wrapped = retained >= MOD or (uint(total) and total < retained)
    seq = a.get("adc_seq")
    checks = [(prefix+"max_entry_to_a3."+k, b.get(k), a.get(k)) for k in DETAIL]
    checks.extend([(prefix+"max_post_a2_seq", route.get("max_post_a2_seq"), seq),
                   (prefix+"max_entry_to_a3_seq", route.get("max_entry_to_a3_seq"), seq),
                   ("diag1_paths."+name+".max_inclusive_seq", path.get("max_inclusive_seq"), seq),
                   (prefix+"max_post_a2_cycles", route.get("max_post_a2_cycles"), a.get("post_a2_cycles"))])
    for key, value, expected in checks:
        if value is None and expected is None:
            continue
        if value is None or expected is None:
            issues.append("A3_EVENT_MISSING")
        elif type(value) is not int or type(expected) is not int or value != expected:
            code = "A3_WRAP_UNCERTAIN" if wrapped else "A3_SINGLE_EVENT_CONFLICT"
            (issues if wrapped else invalid).append(code)
            evidence.append(evidence_row(code, key, value, expected, seq))
