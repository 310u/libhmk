"""Boot-level observations. Never subtract independent maxima."""
from collections import defaultdict
from pathlib import Path

from . import compare, guid
from .analyze import analyze
from .candidate import ROUTES, METRICS
from .campaign import external, load
from .common import digest, require, save
from .records import identifier, read_trials

RETRY = ("requested","executed","recovered","skipped_deadline_before_start","unresolved_deadline_during")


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
    retry = {k:s["retry"].get(k) for k in RETRY}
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
                generation=[prev.get("reset_id"),prev.get("start_serial")])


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


def groups(rows):
    strata = defaultdict(list)
    for r in rows:
        if r["measurement"] != "VALID":
            continue
        for path,route in r["paths"].items():
            if route["count"]:
                key = (r["variant"],r["body_sha256"],identifier(r["conditions"]),path,route["max_seq"],
                       r["metrics"]["primary_seq"],*[r["retry"].get(k) for k in RETRY])
                strata[key].append(r)
    output = []
    for key,items in sorted(strata.items(),key=lambda x:str(x[0])):
        path = key[3]
        output.append(dict(stratum=list(key),ids=[x["measurement_id"] for x in items],
            stats={k:compare.stats([metric(x,path,k) for x in items]) for k in sorted(METRICS)}))
    return output


def metric(row,path,key):
    item = row["paths"][path]
    if key in ("post_a2_cycles","entry_to_a3_cycles"):
        return item.get("max_post" if key=="post_a2_cycles" else "max_a3")
    if key in ("inclusive_cycles","capture_cycles"):
        return item["max_"+key[:-7]]
    return item["detail"].get(key)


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
    return dict(boots=rows,duplicates=duplicates,counts=counts,groups=groups(rows),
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
        return dict(decision="STOP",reasons=["DELIVERY"],table=[])
    if any(len({r["measurement_id"] for r in rows}) != len(rows) or len(rows)<3
           for rows in (base,parent,new)) or len(new)!=h["boots"]:
        hold.add("SAMPLE_COUNT")
    if any(r["verification"]!="verified" or r["measurement"]!="VALID" or
           r["performance"] not in ("PASS","FAIL") or r["conditions"]["startup"]!="dfu_leave"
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
    for label,ref in (("baseline",base),("parent",parent)):
        if not ref or not new:
            continue
        if not hold:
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
        for path in h["paths"]:
            def split(rows):
                result = defaultdict(list)
                for r in rows:
                    item = r["paths"][path]
                    if item["count"]:
                        seq_field = {"capture_cycles":"capture_seq", "post_a2_cycles":"post_seq",
                                     "entry_to_a3_cycles":"a3_seq"}.get(h["metric"],"max_seq")
                        key = (item.get(seq_field),r["metrics"]["primary_seq"],*[r["retry"].get(k) for k in RETRY])
                        result[key].append(r)
                return result
            a,b = split(ref),split(new)
            if not a or a.keys()!=b.keys() or any(key[0] is None for key in a):
                hold.add("STRATA")
            for key in sorted(a.keys() & b.keys(),key=str):
                for field in sorted({h["metric"],*h["non_regression"]}):
                    x,y = [compare.stats([metric(r,path,field) for r in group]) for group in (a[key],b[key])]
                    if min(x["count"],y["count"])<3 or x["missing"] or y["missing"]:
                        hold.add("MISSING")
                        continue
                    delta = y["median"]-x["median"]
                    higher = field==h["metric"] and h["direction"]=="higher"
                    gain = delta if higher else -delta
                    loss = x["min"]-y["min"] if higher else y["max"]-x["max"]
                    tolerance = h["non_regression"].get(field,h["tolerance"])
                    if loss>tolerance or gain < -tolerance:
                        bad.add("REGRESSION_"+field)
                    if field==h["metric"] and label=="parent":
                        hits.append(gain>=h["minimum"])
                    table.append(dict(reference=label,path=path,stratum=list(key),field=field,unit="cycles",
                                     before=x,after=y,absolute=delta,relative=delta/x["median"] if x["median"] else None,
                                     tolerance=tolerance,ids=[sorted(r["measurement_id"] for r in g) for g in (a[key],b[key])]))
    if any(hits) and not all(hits):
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
                table=table,threshold=h["minimum"],source="phase.json")


def evaluate(c):
    s = c.state
    if s["state"]=="DECIDED":
        return load(c.folder/"decision.json")
    c.guard()
    require(s["state"]=="ANALYZED","NOT_ANALYZED",8)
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
        f.write(f"\nphase.json, target {result['threshold']} cycles\n")
        for item in result["table"]:
            f.write(f"\n- {item}\n")
    promote = result["decision"]=="ACCEPT"
    changes = dict(accepted=s["candidate_id"],accepted_image=s["image"],accepted_hash=identifier(load(c.folder/"files.json"))) if promote else {}
    reason = "TARGET_REACHED" if promote else "LIMIT" if not min(s["remaining"][k] for k in ("trials","boots")) else None
    c.record("MANUAL_REVIEW" if result["decision"]=="STOP" else "DECIDED",seal=[c.folder/k for k in ("boots.json","decision.json","decision.md")],
             decision=result["decision"],observations=result["reasons"],active=False,
             stop_reason=reason,last_success="DECIDED",**changes)
    return result
