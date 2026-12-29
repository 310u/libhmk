import json
from pathlib import Path
import tempfile

from .analyze import analyze
from .common import require, save
from .compare import compare, markdown
from .export import handoff, share
from .records import read_trials


def remaining(root):
    if not root or not (root/"session.json").is_file():
        return {}
    config = json.loads((root/"session.json").read_text())
    return dict(trials=config["max_trials"]-len(list(root.glob("trial-????"))),
                writes=config["max_writes"]-len(list(root.glob("trial-????/write.json"))))


def process(args, out):
    root = getattr(args, "session", None)
    budget = remaining(root)
    if args.command == "status":
        trials = []
        for folder in sorted(root.glob("trial-????")):
            previous = {}
            for name in ("intent", "result", "failure", "measurement"):
                file = folder/"delivery"/(name+".json")
                if file.is_file():
                    previous.update({k:v for k,v in json.loads(file.read_text()).items()
                                     if k in ("execution_id", "measurement_id", "delivery", "written", "error")})
            trials.append(dict(trial=folder.name, previous_execution=previous, write_record=(folder/"write.json").exists()))
        require(budget, "SESSION", 2)
        history = root/"history.jsonl"
        out["history"] = [json.loads(line) for line in history.read_text().splitlines()] if history.exists() else []
        for entry in out["history"]:
            if type(entry.get("trial_id")) is int and entry["stage"] in ("STOPPED", "COMPLETED", "MEASURED"):
                for trial in trials:
                    if trial["trial"] == f"trial-{entry['trial_id']:04}":
                        trial["previous_execution"].update(entry)
        out["blocked"] = ["WRITE_LIMIT"] if budget["writes"] <= 0 else []
        out.update(session_id=json.loads((root/"session.json").read_text())["session_id"],
                   remaining=budget, trials=trials)
        return
    paths = [args.baseline, *args.trial] if args.command == "compare" else [
        root if root.is_file() else root/f"trial-{args.trial:04}"]
    records = list(read_trials(paths[0]))
    if args.command == "compare":
        require(len(records) == 1, "SELECT_ONE_BASELINE", 2)
        records.extend(r for path in paths[1:] for r in read_trials(path))
    summaries = [analyze(r) for r in records]
    dest = Path(tempfile.mkdtemp(prefix="hmk-analysis-"))
    out.update(artifacts=[str(dest)], stage="ANALYZED", next_actions=["REVIEW"])
    if args.command == "compare" or len(summaries)>1:
        result = compare(summaries, getattr(args, "change", None))
        save(dest/"comparison.json", result)
        (dest/"comparison.md").write_text(markdown(result))
        out["comparison"] = result
    for i, summary in enumerate(summaries):
        folder = dest if len(summaries)==1 else dest/f"record-{i+1}"
        folder.mkdir(exist_ok=True)
        save(folder/"summary.json", summary)
        save(folder/"handoff.json", handoff(summary, budget))
    if len(summaries)==1:
        out.update(summaries[0])
    if args.command == "export":
        require(len(records)==1, "SELECT_ONE", 2)
        share(args.output, records[0], summaries[0], budget)
        out["artifacts"].append(str(args.output))
    if getattr(args, "gate", False):
        if args.command == "compare" and not result["baseline_valid"]:
            return 6
        if any(s["measurement"] != "VALID" or s["performance"] == "INCONCLUSIVE" for s in summaries):
            return 6
        if any(s["performance"] == "FAIL" for s in summaries):
            return 7
