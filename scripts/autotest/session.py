"""One request, one immutable intent; one directory per independent boot."""
import json
import os
import uuid

from . import dfu, reuse
from .execution import notify
from .common import Stop, require, save
from .analyze import analyze
from .records import identifier, read_trials


def event(root, execution_id, stage, **details):
    with (root/"history.jsonl").open("a") as f:
        f.write(json.dumps(dict(execution_id=execution_id, stage=stage, **details))+"\n")
        f.flush()
        os.fsync(f.fileno())


def check_idle(root):
    require(not (root/"STOP").exists(), "STOP_REQUESTED", 8)
    for path in root.glob("execution-*/intent.json"):
        require((path.parent/"result.json").is_file(), "INTERRUPTED", 8)
    for folder in root.glob("trial-????/delivery"):
        require((folder/"result.json").is_file(), "MANUAL_REVIEW", 8)


def start(root, out, plan):
    check_idle(root)
    eid = uuid.uuid4().hex
    out.update(execution_id=eid, stage="STARTED")
    path = root/("execution-"+eid)
    path.mkdir()
    save(path/"intent.json", plan)
    event(root, eid, "STARTED", trial=out.get("trial_id"))
    return path


def finish(root, request, out, stage, **details):
    out.update(stage=stage, **details)
    details.update({key: out[key] for key in ("trial_id", "measurement_id", "delivery", "written",
                    "artifacts", "status", "reason_code", "conditions") if key in out})
    save(request/"result.json", details | dict(stage=stage, execution_id=out["execution_id"]))
    event(root, out["execution_id"], stage, **details)


def execute(root, folder, plan, pid, manifest, data, known, audit, runner, out):
    request = start(root, out, plan)
    results = []
    total = plan["repeat"]
    count = len(list(root.glob("trial-????")))
    out.update(next_actions=["MANUAL_REVIEW"], measurements=results)
    started = 0
    try:
        for index in range(total):
            trial = folder if not index else root/f"trial-{count+index:04}"
            number = int(trial.name[-4:])
            context = dict(execution_id=out["execution_id"], measurement_id=uuid.uuid4().hex,
                           conditions=plan["conditions"], session_id=out["session_id"],
                           trial_id=number, port=plan["settings"]["port"])
            out.update(context, stage="PREPARE", delivery="UNKNOWN", written=False, artifacts=[])
            require(not (root/"STOP").exists(), "STOP_REQUESTED", 8)
            started += 1
            if index:
                trial.mkdir()
            out["artifacts"] = [str(trial)]
            if index:
                save(trial/"variant.json", plan["variant"])
                reuse.copy_artifacts(folder, trial, manifest)
            reuse.verify(trial, manifest, audit)
            require(identifier(json.loads((root/(pid+".json")).read_text())) == pid
                    and identifier(plan) == pid, "INVALID_PLAN")
            out.update(stage="DELIVERY")
            execution = trial/"delivery"
            execution.mkdir()
            save(execution/"intent.json", plan)
            event(root, out["execution_id"], "DELIVERY", measurement_id=context["measurement_id"],
                  trial=number, remaining_writes=plan["remaining_writes"])

            def count_write():
                require(not plan["no_write"] and plan["remaining_writes"] > 0, "WRITE_LIMIT", 8)
                notify("WRITING")
                save(trial/"write.json", pid)
                out["written"] = None

            try:
                notify("BOOT", **context)
                child = runner(execution)

                def checked(*args, **kwargs):
                    require(not (root/"STOP").exists(), "STOP_REQUESTED", 8)
                    notify("CHECK")
                    return child(*args, **kwargs)

                result = dfu.deliver(execution, checked, data, known, plan["variant"],
                                     count_write, no_write=plan["no_write"], context=context)
                out.update(result)
                save(execution/"result.json", result)
            except Exception as exc:
                if out["delivery"] == "UNKNOWN" and str(exc) != "STOP_REQUESTED":
                    out["delivery"] = "FAIL"
                out["recovery"] = "DFU possible; inspect USB and saved logs. See docs/autotest/README.md"
                save(execution/"failure.json", dict(error=str(exc), recovery=out["recovery"]))
                raise
            out["stage"] = "ANALYZE"
            summary = analyze(next(read_trials(trial)))
            results.append(dict(**context, **result, measurement=summary["measurement"],
                                performance=summary["performance"]))
            notify("OBSERVED", item=results[-1])
            out["stage"] = "OBSERVED"
            event(root, out["execution_id"], "OBSERVED", **{k:v for k,v in results[-1].items()
                                                           if k != "execution_id"})
            if total > 1:
                require(summary["delivery"] in ("PASS", "PASS_WITH_WARNING")
                        and summary["measurement"] == "VALID", "INVALID_MEASUREMENT", 6)
            if index+1 < total:
                require(summary["performance"] == "PASS" or
                        (summary["performance"] == "FAIL" and plan["continue_on_performance_fail"]),
                        "PERFORMANCE_STOP", 8)
        finish(root, request, out, "COMPLETED", measurements=results, unperformed=0,
               completed=total, failed=0, failed_trial=None, unstarted=0,
               remaining_writes=plan["remaining_writes"]-sum(x["written"] for x in results))
        out["next_actions"] = ["REVIEW"]
    except Exception as exc:
        out.update(status="FAILED", reason_code="BUSY" if isinstance(exc, BlockingIOError) else str(exc))
        finish(root, request, out, "STOPPED", measurements=results, stop_reason=str(exc),
               stopped_at=out["stage"], completed=len(results), failed=started-len(results),
               failed_trial=out["trial_id"] if started > len(results) else None, unstarted=total-started,
               unperformed=total-len(results), remaining_writes=plan["settings"]["max_writes"]-
               len(list(root.glob("trial-????/write.json"))))
        raise
