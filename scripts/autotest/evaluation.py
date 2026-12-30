"""Boot-level observations. Never subtract independent maxima."""
from collections import Counter, defaultdict
import json
import re
from pathlib import Path

from . import compare, guid
from .analyze import analyze
from .candidate import ROUTES, METRICS, RULE_VERSION, validate_hypothesis, check_saved
from .v6 import uint
from .campaign import external, load
from .common import Stop, digest, require, save
from .records import identifier, read_trials

SKIPPED = tuple("skipped_"+k for k in ("global", "not_reobservable", "stable", "cap",
                                          "deadline_before_start", "other"))
UNRESOLVED = tuple("unresolved_"+k for k in ("global", "deadline_during", "deadline_next_start",
                                                "stable_reject", "cap", "other"))
RECOVERED = ("recovered_normal", "recovered_one_step", "recovered_step0")
RETRY = ("requested", "executed", "recovered", "attempts", "unresolved") + SKIPPED + UNRESOLVED + RECOVERED
RETRY_FIELDS = RETRY + ("skipped_other_detail",)


def difference(a,b):
    return None if a is None or b is None else a-b


def event(e,period,post):
    e = dict(e)
    inc = e.get("inclusive_cycles")
    e["other_post_cycles"] = difference(e.get("post_core_cycles"),e.get("capture_cycles"))
    if all(e.get(k) is not None for k in ("core_cycles","capture_cycles","other_post_cycles","inclusive_cycles")):
        require(e["other_post_cycles"] >= 0 and e["core_cycles"]+e["capture_cycles"]+
                e["other_post_cycles"] == inc,"EVENT_SUM",8)
    for item in (post.get("max_inclusive"),post.get("max_entry_to_a3")):
        if item and all(e.get(k) is not None and e[k] == item.get(k)
                        for k in ("reset_id","start_serial","adc_seq","inclusive_cycles")):
            e.update(post_a2_cycles=item["post_a2_cycles"],entry_to_a3_cycles=item["entry_to_a3_cycles"])
    a3 = e.get("entry_to_a3_cycles")
    if a3 is not None:
        require(inc+e["post_a2_cycles"] == a3,"A3_SUM",8)
    interval = e.get("next_entry_interval") if e.get("next_state") == 1 else None
    e.update(next_entry_interval=interval,interval_minus_inclusive=difference(interval,inc),
             interval_minus_a3=difference(interval,a3),margin_inclusive=difference(period,inc),
             margin_a3=difference(period,a3),margin_interval=difference(period,interval))
    return e


def boot(s):
    prev = event(s["previous"],s["period_cycles"],{})
    primary = s["primary"]
    snap = s["snapshot"]
    retry = {k:s["retry"].get(k) for k in RETRY_FIELDS}
    routes = {}
    for name in ROUTES:
        path = s["paths"].get(name) or {}
        post = (s["post_a2"].get("paths") or {}).get(name) or {}
        items = [e for e in (prev,primary,*s["events"].values()) if isinstance(e,dict)
                 and e.get("path") == name and e.get("adc_seq") == path.get("max_inclusive_seq")
                 and e.get("inclusive_cycles") == path.get("max_inclusive_cycles")]
        detail = event(items[0],s["period_cycles"],post) if items and path.get("count") else {}
        routes[name] = dict(count=path.get("count"), max_seq=path.get("max_inclusive_seq"),
                            max_post=post.get("max_post_a2_cycles") if post.get("count") else None,
                            post_seq=post.get("max_post_a2_seq"),
                            max_a3=post.get("max_entry_to_a3_cycles") if post.get("count") else None,
                            a3_seq=post.get("max_entry_to_a3_seq"),
                            capture_seq=path.get("max_capture_seq"),detail=detail,
                            max_capture=path.get("max_capture_cycles") if path.get("count") else None,
                            max_inclusive=path.get("max_inclusive_cycles") if path.get("count") else None)
    metrics = dict(period=s["period_cycles"], ht=routes["startup_ht"]["max_inclusive"],
                   primary_seq=primary.get("adc_seq"),primary_inclusive=primary.get("inclusive_cycles"),
                   over=s["inclusive_over_period"],gpio=s["entry_gpio_max"],usb=s["usb_c1"],
                   overlap=s["usb_overlap"],**{k:retry[k] for k in RETRY[:3]})
    metrics.update({k:prev.get(k) for k in ("core_cycles","capture_cycles","other_post_cycles",
                    "inclusive_cycles","next_entry_interval","interval_minus_inclusive")})
    conditions = compare.parameters(compare.row(s))
    for key in ("body_sha256","path","retry"):
        conditions.pop(key)
    conditions.update(period=s["period_cycles"], wait=30 if (s["wait_seconds"] or 0)>=30 else None,
                      guid=s.get("guid"),toolchain=s.get("toolchain"),flags=s.get("flags"))
    result = {k:s[k] for k in ("measurement_id","execution_id","session_id","trial_id","delivery",
              "measurement","performance","verification","written","variant","reason_codes","evidence",
              "reason","detail","body_sha256","sha256","deferred","c1_active","usb_unknown")}
    return dict(**result,metrics=metrics,previous=prev,primary=primary,paths=routes,retry=retry,
                publications=snap.get("published_generations"),rejected=snap.get("rejected_frames"),
                fallback=snap.get("fallback_count"),conditions=conditions,
                retry_issues=retry_issues(retry),
                generation=[s["c1_config"].get(k) for k in ("reset_id", "start_serial")])


def provenance(path,s):
    if path.is_file():
        return
    trial = path.parent if path.name == "delivery" else path
    if not (trial/"manifest.json").exists() or s["verification"] != "verified":
        return
    m = load(trial/"manifest.json")
    files = m["files"]
    if not all(key in files for key in ("guid.json","metadata.h","platformio.ini","firmware.bin")):
        return
    versions = {}
    for name in files:
        if name.endswith(".argv") and name[:-5]+".log" in files:
            cmd = load(trial/name)
            if cmd[-1:] == ["--version"]:
                versions[Path(cmd[0]).name] = files[name[:-5]+".log"]
    for name in ("guid.json","metadata.h","platformio.ini","firmware.bin"):
        require(digest((trial/name).read_bytes()) == files[name],"LOCAL_CHANGED",8)
    info = guid.provenance((trial/"firmware.bin").read_bytes()[:-16],trial/"metadata.h",load(trial/"guid.json"))
    require(all(m[k] == v for k,v in info.items()) and s["sha256"] == m["sha256"],"GUID_CHANGED",8)
    s.update(guid=info["ms_os_20_guid"],flags=files["platformio.ini"],
             toolchain=identifier(versions) if len(versions)>=2 else None)


def retry_issues(values):
    errors = []
    if not isinstance(values, dict) or any(not uint(values.get(k)) for k in RETRY):
        return ["RETRY_COUNTER"]
    if (values["skipped_other"] or values.get("skipped_other_detail") is not None) and not uint(
            values.get("skipped_other_detail")):
        errors.append("RETRY_DETAIL")
    executed = values["executed"]
    if values["requested"] != executed + sum(values[k] for k in SKIPPED):
        errors.append("RETRY_REQUESTED")
    if executed != values["recovered"] + values["unresolved"]:
        errors.append("RETRY_EXECUTED")
    for name, parts in (("unresolved", UNRESOLVED), ("recovered", RECOVERED)):
        if values[name] != sum(values[k] for k in parts):
            errors.append("RETRY_"+name.upper())
    if not executed <= values["attempts"] <= 2*executed:
        errors.append("RETRY_ATTEMPTS")
    return errors


def retry_key(row):
    values = row["retry"]
    return tuple(values[k] for k in RETRY) + (
        values.get("skipped_other_detail") if values["skipped_other"] else None,)


def sample(row, path, field):
    spec = METRICS[field]
    route = row["paths"][path]
    if not uint(route.get("count")) or not route["count"]:
        return None, None, "UNOBSERVED"
    src = route
    if spec.seq == "adc_seq":
        src = route.get("detail") or {}
        generation = [src.get("reset_id"), src.get("start_serial")]
        if (not all(map(uint, generation)) or generation != row.get("generation")
                or src.get("path") != path or not uint(route.get("max_seq"))
                or src.get("adc_seq") != route["max_seq"]
                or src.get("inclusive_cycles") != route.get("max_inclusive")):
            return None, None, "DETAIL_GENERATION"
        if field == "next_entry_interval" and src.get("next_state") != 1:
            return None, src.get("adc_seq"), "NEXT_ENTRY"
    if spec.seq in ("post_seq", "a3_seq") and row.get("variant") != "on":
        return None, None, "OFF_UNMEASURED"
    seq = src.get(spec.seq)
    if not uint(seq):
        return None, None, "MISSING_SEQ"
    value = src.get(spec.value)
    return (value, seq, None) if uint(value) else (None, seq, "MISSING_VALUE")


def split(rows, path, field):
    """Each metric owns its sequence. Firmware identity is separated by the caller."""
    strata = defaultdict(list)
    for r in sorted(rows, key=lambda x: x["measurement_id"]):
        value, seq, issue = sample(r, path, field)
        errors = retry_issues(r.get("retry"))
        classification = None if errors else retry_key(r)
        if issue:
            errors.append(issue)
        if r["measurement"] != "VALID":
            errors.append("INVALID_MEASUREMENT")
        key = (r["variant"], identifier(r["conditions"]), path, field, seq,
               r["metrics"]["primary_seq"], classification)
        strata[key].append((r["measurement_id"], None if errors else value, errors))
    return strata


def describe(key):
    variant, conditions, path, field, seq, primary, retry = key
    spec = METRICS[field]
    return dict(variant=variant, path=path, field=field, seq=seq, unit=spec.unit,
                source="phase.json", direction=spec.direction,
                value_key=spec.value, seq_key=spec.seq,
                stratum=dict(variant=variant, path=path, field=field, conditions=conditions,
                             primary_seq=primary, seq=seq,
                             retry=dict(zip(RETRY_FIELDS, retry)) if retry else None))


def summarize(items):
    return dict(**compare.stats([v for _,v,_ in items]), ids=[mid for mid,_,_ in items],
                reasons=sorted({err for _,_,issues in items for err in issues}))


def groups(rows):
    images = defaultdict(list)
    for r in rows:
        if r["measurement"] == "VALID":
            images[r["body_sha256"]].append(r)
    output = []
    for image, boots in sorted(images.items(), key=lambda pair: str(pair[0])):
        for path in ROUTES:
            if not any(r["paths"][path]["count"] for r in boots):
                continue
            for field in sorted(METRICS):
                for key, items in sorted(split(boots, path, field).items(), key=lambda x: str(x[0])):
                    stats = summarize(items)
                    output.append(dict(**describe(key), body_sha256=image, stats=stats,
                                       ids=stats["ids"], reasons=stats["reasons"]))
    return output


def performance(rows):
    boot_codes, counts, invalid = {}, Counter(), []
    for row in rows:
        mid = row["measurement_id"]
        reasons = row.get("reason_codes")
        codes = reasons.get("performance") if isinstance(reasons, dict) else None
        if not isinstance(codes, list) or not all(
                isinstance(k, str) and re.fullmatch(r"[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)*", k)
                for k in codes):
            invalid.append(mid)
            boot_codes[mid] = None
            continue
        if row["performance"] not in ("PASS","FAIL") or bool(codes) != (row["performance"] == "FAIL"):
            invalid.append(mid)
        boot_codes[mid] = sorted(set(codes))
        counts.update(boot_codes[mid])
    total = len(rows)

    def rate(count):
        return dict(count=count, denominator=total, rate=count/total if total else None)

    return dict(total=total, passed=rate(sum(r["performance"] == "PASS" for r in rows)),
                failed=rate(sum(r["performance"] == "FAIL" for r in rows)),
                by_reason={k:rate(counts[k]) for k in sorted(counts)}, boots=boot_codes,
                invalid=sorted(invalid))


def performance_changes(before, after, bad):
    changes = {}
    if before["invalid"] or after["invalid"] or not before["total"] or not after["total"]:
        return changes
    n, m = before["total"], after["total"]
    if before["failed"]["count"]*m < after["failed"]["count"]*n:
        bad.add("FAIL_RATE")
    for code in sorted(before["by_reason"].keys() | after["by_reason"].keys()):
        a = before["by_reason"].get(code, {}).get("count", 0)
        b = after["by_reason"].get(code, {}).get("count", 0)
        if not a:
            changes[code] = "NEW"
            bad.add("NEW_VIOLATION")
        elif not b:
            changes[code] = "RESOLVED"
        elif a*m < b*n:
            changes[code] = "INCREASED"
            bad.add("VIOLATION_RATE")
        else:
            changes[code] = "DECREASED" if a*m > b*n else "CONTINUED"
    return changes


def compare_layers(label, ref, new, h, hold, bad, hits, table):
    for path in h["paths"]:
        for field in sorted({h["metric"], *h["non_regression"]}):
            a, b = split(ref, path, field), split(new, path, field)
            if {k[-1] for k in a} != {k[-1] for k in b}:
                hold.add("RETRY_STRATA")
            for key in sorted(a.keys() | b.keys(), key=str):
                x, y = summarize(a.get(key, [])), summarize(b.get(key, []))
                reasons = set(x["reasons"] + y["reasons"])
                if key not in a or key not in b:
                    reasons.add("STRATA")
                if min(x["count"], y["count"]) < 3 or x["missing"] or y["missing"]:
                    reasons.add("MISSING")
                delta = loss = None
                tolerance = h["non_regression"].get(field, h["tolerance"])
                if field == h["metric"]:
                    tolerance = min(tolerance, h["tolerance"])
                if reasons:
                    hold.update(reasons)
                else:
                    delta = y["median"] - x["median"]
                    loss = y["max"] - x["max"]
                    if max(loss, delta) > tolerance:
                        reasons.add("REGRESSION_"+field)
                        bad.update(reasons)
                    if field == h["metric"] and label == "parent":
                        hit = -delta >= h["minimum"]
                        hits.append(hit)
                        reasons.add("TARGET_MET" if hit else "TARGET_MISSED")
                table.append(dict(**describe(key), reference=label, before=x, after=y,
                                  absolute=delta, worst_delta=loss, tolerance=tolerance,
                                  relative=delta/x["median"] if delta is not None and x["median"] else None,
                                  reasons=sorted(reasons) or ["NON_REGRESSION"]))


def markdown_details(report):
    keys = ("rule_version", "decision", "reasons", "performance_groups", "violations",
            "retry_by_boot", "threshold", "table", "groups")
    data = {k:report[k] for k in keys if k in report}
    return "\n## A3 evidence\n\n```json\n" + json.dumps(data, indent=2, sort_keys=True) + "\n```\n"


def collect(paths):
    table, identity, duplicates, origins = {},{},[],{}
    kinds = set()
    for path in paths:
        path = Path(path).absolute()
        kinds.add(path.is_file())
        require(len(kinds)==1,"UNRESOLVED_LOCAL_ZIP_IDENTITY",8)
        for record in read_trials(path):
            mid = record["measurement_id"]
            require(mid and record["session_id"] and record["trial_id"],"MISSING_ID",6)
            origin = (record["session_id"],record["trial_id"])
            require(origins.setdefault(origin,mid) == mid, "BOOT_ID_CONFLICT",8)
            fp = identifier(record)
            if mid in identity:
                require(identity[mid] == fp,"ID_CONFLICT",8)
                duplicates.append(mid)
                continue
            identity[mid] = fp
            s = analyze(record)
            provenance(path,s)
            table[mid] = s
    require(table,"EMPTY",2)
    summaries = [table[k] for k in sorted(table)]
    rows = [boot(s) for s in summaries]
    valid = [r for r in rows if r["measurement"] == "VALID"]
    counts = dict(requested=len(rows),started=len(rows),completed=len(valid),invalid=len(rows)-len(valid),
                  unperformed=0,fail=sum(r["performance"]=="FAIL" for r in valid),
                  fault=sum(r["metrics"]["primary_seq"] is not None for r in valid),
                  fallback=sum(bool(r["fallback"]) for r in valid),denominator=len(valid))
    off = [r["metrics"] for r in valid if r["variant"]=="off"]
    reasons = {"REPLAY_ONLY"}
    if any(r["verification"]!="verified" for r in rows):
        reasons.add("RECORDED_ONLY")
    if any(r["conditions"]["rgb"]=="unknown" for r in rows):
        reasons.add("UNKNOWN_RGB")
    if any(r["measurement"]!="VALID" for r in rows):
        reasons.add("EXCLUDED_MEASUREMENT")
    if len({r["variant"] for r in rows})>1:
        reasons.add("VARIANT_CONTRAST_ONLY")
    for r in valid:
        seq = r["metrics"]["primary_seq"]
        r["observations"] = []
        if seq is not None and any(x["variant"]==r["variant"] and
                (x["metrics"]["primary_seq"] or 0)>seq and
                (x["publications"] or 0)>(r["publications"] or 0) for x in valid):
            r["observations"].append("EARLY_FAULT_FEWER_PUBLICATIONS")
    reasons.update(err for r in rows for err in r["retry_issues"])
    return dict(rule_version=RULE_VERSION, performance_groups={"replay":performance(rows)},
                retry_by_boot={r["measurement_id"]:r.get("retry") for r in rows},
                boots=rows,duplicates=duplicates,counts=counts,groups=groups(rows),
                off_equal=bool(off) and len({identifier(m) for m in off}) == 1,
                occurrence={p:sum(bool(r["paths"][p]["count"]) for r in valid) for p in ROUTES},
                comparison=compare.compare(summaries),
                decision="STOP" if any(r["delivery"]=="FAIL" for r in rows) else "HOLD",reference_only=True,
                reasons=sorted(reasons),accepted=0)


def replay(paths,output):
    report = collect(paths)
    external(output).mkdir(mode=0o700)
    save(output/"report.json",report)
    with (output/"report.md").open("x") as f:
        f.write(compare.markdown(report["comparison"]))
        f.write(f"\n{report['decision']} — replay only. Trial maxima, cycles.\n")
        f.write(markdown_details(report))
        for r in report["boots"]:
            f.write(f"\n- {r['measurement_id']} {r['metrics']} {r['retry']}\n")
    return report


def safety(rows):
    keys = dict(fallback=lambda r:bool(r["fallback"]), fault=lambda r:r["metrics"]["primary_seq"] is not None,
                overlap=lambda r:r["metrics"]["overlap"],rejected=lambda r:r["rejected"],
                dropped=lambda r:r["deferred"]["dropped_count"],pending=lambda r:r["deferred"]["pending_count"],
                budget=lambda r:r["deferred"]["budget_exhausted_count"])
    return {k:sum(fn(r) for r in rows)/len(rows) for k,fn in keys.items()}


def decide(base,parent,new,h):
    hold,bad,hits,table = set(),set(),[],[]
    all_rows = base+parent+new
    if any(r["delivery"] not in ("PASS","PASS_WITH_WARNING") for r in all_rows):
        return dict(decision="STOP",reasons=["DELIVERY"],table=[],rule_version=RULE_VERSION)
    try:
        validate_hypothesis(h)
    except Stop:
        return dict(decision="HOLD", reasons=["INVALID_HYPOTHESIS"], table=[], rule_version=RULE_VERSION)
    if any(not isinstance(r.get("measurement_id"), str) or not r["measurement_id"].strip()
           for r in all_rows):
        return dict(decision="HOLD", reasons=["SAMPLE_COUNT"], table=[], rule_version=RULE_VERSION)
    profiles = {name:performance(rows) for name,rows in
                (("baseline",base),("parent",parent),("candidate",new))}
    if any(profile["invalid"] for profile in profiles.values()):
        hold.add("PERFORMANCE_EVIDENCE")
    violations = {name:performance_changes(profiles[name], profiles["candidate"], bad)
                  for name in ("baseline","parent")}
    hold.update(issue for r in all_rows for issue in retry_issues(r.get("retry")))
    if any(len({r["measurement_id"] for r in rows}) != len(rows) or len(rows)<3
           for rows in (base,parent,new)) or len(new)!=h["boots"]:
        hold.add("SAMPLE_COUNT")
    required = {"startup","rgb","cable","idle","hmkconf","variant","port","version","wait",
                "guid","toolchain","flags","build_kind","build_fingerprint","period","period_n",
                "compare_k","adc_hz","hclk_hz","tmr2_hz","requested_delay_us","delay"}
    if any(r["verification"]!="verified" or r["measurement"]!="VALID" or
           r["performance"] not in ("PASS","FAIL") or not required <= r["conditions"].keys()
           or r["conditions"]["startup"]!="dfu_leave" or r["conditions"]["variant"] != r["variant"]
           or any(v in (None,"unknown") for v in r["conditions"].values()) for r in all_rows):
        hold.add("REFERENCE_ONLY")
    if len({identifier(r["conditions"]) for r in all_rows}) != 1:
        hold.add("CONDITIONS")
    if any(len({r.get("sha256") for r in group})>1 for group in (base,parent,new)):
        hold.add("IMAGE_MIX")
    if any(r["publications"] is None or r["fallback"] is None or r["rejected"] is None
           or r["usb_unknown"] != 0 or r["metrics"]["overlap"] is None
           or not r["deferred"].get("complete") or any(r["deferred"].get(k) is None for k in
               ("dropped_count","pending_count","budget_exhausted_count")) for r in all_rows):
        hold.add("INCOMPLETE")
    if any(r["performance"]=="PASS" and (not r["c1_active"] or not r["publications"]
           or r["fallback"] or r["metrics"]["primary_seq"] is not None) for r in new):
        hold.add("C1")
    sufficient = not hold
    for label,ref in (("baseline",base),("parent",parent)):
        if not ref or not new:
            continue
        if sufficient:
            old,s = safety(ref),safety(new)
            bad.update(k for k in old if s[k]>old[k])
            if (min(r["publications"] for r in new)<min(r["publications"] for r in ref)
                    or sum(r["publications"] for r in new)*len(ref)<sum(r["publications"] for r in ref)*len(new)):
                bad.add("PUBLICATION_LOSS")
            for path in ROUTES:
                if any(r["paths"][path]["count"] for r in ref) and not any(r["paths"][path]["count"] for r in new):
                    if path.endswith("_fault"):
                        hold.add("FAULT_PATH_GONE")
                    else:
                        bad.add("PATH_LOSS")
        def first(rows):
            return min((r["metrics"]["primary_seq"] for r in rows
                        if r["metrics"]["primary_seq"] is not None),default=float("inf"))
        if first(new)<first(ref):
            bad.add("EARLY_FAULT")
        compare_layers(label, ref, new, h, hold, bad, hits, table)
    if not bad and any(hits) and not all(hits):
        hold.add("MIXED")
    if hold:
        decision="HOLD"
    elif bad or not hits or not all(hits):
        decision="REJECT"
    elif all(r["performance"]=="PASS" for r in new):
        decision="ACCEPT"
    else:
        decision="IMPROVED"
    return dict(decision=decision,reasons=sorted(hold|bad) or [decision if all(hits) else "TARGET_MISSED"],
                rule_version=RULE_VERSION, performance_groups=profiles, violations=violations,
                retry_by_boot={name:{r["measurement_id"]:r.get("retry") for r in rows}
                               for name,rows in (("baseline",base),("parent",parent),("candidate",new))},
                table=table,threshold=h["minimum"],source="phase.json")


def evaluate(c):
    s = c.state
    if s["state"]=="DECIDED":
        prior = load(c.folder/"decision.json")
        if prior.get("rule_version") != RULE_VERSION:
            return dict(decision="HOLD", reasons=["LEGACY_RULE"], historical=prior,
                        counts=prior["counts"], rule_version=None)
        return prior
    c.guard()
    require(s["state"]=="ANALYZED","NOT_ANALYZED",8)
    check_saved(c)
    base = load(c.root/"baseline/boots.json")
    parent = base if s["accepted"]==c.config["base_sha"] else load(
        c.root/"candidates"/s["accepted"]/"boots.json")
    report = collect(sorted(c.folder.glob("session-*/trial-????")))
    rows = report["boots"]
    require(not {r["measurement_id"] for r in rows}.intersection(r["measurement_id"] for r in base+parent)
            and sorted(r["measurement_id"] for r in rows)==sorted(s["measurement_ids"])
            and all(r["sha256"]==s["image"] and r["body_sha256"]==s["body"] for r in rows),
            "MEASUREMENT_CHANGED",8)
    result = decide(base,parent,rows,s["hypothesis"])
    result.update(counts=report["counts"],a2=report["comparison"],diff=s["candidate_diff_sha256"],
                  groups=report["groups"],occurrence=report["occurrence"])
    c.record("ANALYZED",active=True)
    save(c.folder/"boots.json",rows)
    save(c.folder/"decision.json",result)
    with (c.folder/"decision.md").open("x") as f:
        f.write(compare.markdown(report["comparison"])+f"\n{result['decision']} {result['reasons']}\n")
        f.write(markdown_details(result))
    promote = result["decision"]=="ACCEPT"
    changes = dict(accepted=s["candidate_id"],accepted_image=s["image"],accepted_hash=identifier(load(c.folder/"files.json"))) if promote else {}
    reason = "TARGET_REACHED" if promote else "LIMIT" if not min(s["remaining"][k] for k in ("trials","boots")) else None
    if result["decision"] == "STOP":
        reason = result["reasons"][0]
    c.record("MANUAL_REVIEW" if result["decision"]=="STOP" else "DECIDED",seal=[c.folder/k for k in ("boots.json","decision.json","decision.md")],
             decision=result["decision"],rule_version=RULE_VERSION,observations=result["reasons"],active=False,
             stop_reason=reason,last_success="DECIDED",**changes)
    return result
