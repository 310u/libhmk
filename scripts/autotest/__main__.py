import argparse
import fcntl
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import uuid

from . import build, device, dfu
from .common import ROOT, Runner, Stop, digest, require, save


class Parser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, allow_abbrev=False, **kwargs)

    def error(self, message):
        raise Stop(message, 2)


def parse():
    parser = Parser()
    subs = parser.add_subparsers(dest="command", required=True)
    for name in ("doctor", "init", "build", "plan", "run"):
        sub = subs.add_parser(name)
        sub.add_argument("--json", action="store_true")
        if name != "doctor":
            sub.add_argument("--session", type=Path, required=True)
        if name == "init":
            sub.add_argument("--port", choices=[device.PORT], required=True)
            for limit in ("trials", "writes"):
                sub.add_argument("--max-"+limit, type=int, choices=range(1,11), default=10)
        if name in ("build", "plan"):
            sub.add_argument("--variant", choices=["off", "on"], required=True)
        if name == "plan":
            sub.add_argument("--recovery", type=Path)
        if name == "run":
            sub.add_argument("--plan-id", required=True)
            sub.add_argument("--execute", action="store_true")
            sub.add_argument("--allow-flash", action="store_true")
    return parser.parse_args()


def doctor(out):
    folder = Path(tempfile.mkdtemp(prefix="hmk-doctor-"))
    out["artifacts"].append(str(folder))
    run = Runner(folder, 3)
    tools = {name: shutil.which(name) for name in ("pio", "git", "dfu-util", "dfu-suffix", "objdump")}
    out.update(tools=tools, python=sys.version, free=shutil.disk_usage(folder).free,
               usb=device.inventory(), hidraw=bool(importlib.util.find_spec("hidraw")))
    if tools["git"]:
        out["head"] = run("git", "rev-parse", "HEAD")[1].strip()
    rc, log = run(sys.executable, "-m", "scripts.autotest.device", "list", check=False)
    out["hid_access"] = rc == 0
    require(all(tools.values()) and out["hidraw"] and out["free"] > 0 and rc == 0,
            "DOCTOR_FAILED")


def load(path):
    return json.loads(path.read_text())


def identifier(plan):
    return digest(json.dumps(plan, sort_keys=True).encode())


def process(args, out):
    if args.command == "doctor":
        return doctor(out)
    root = args.session.resolve()
    require(not root.is_relative_to(ROOT), "EXTERNAL_SESSION_REQUIRED", 2)
    config = root/"session.json"
    if args.command == "init":
        root.mkdir(parents=True, mode=0o700)
        save(config, dict(session_id=uuid.uuid4().hex, port=args.port,
                          max_trials=args.max_trials, max_writes=args.max_writes))
    settings = load(config)
    out["session_id"] = settings["session_id"]
    require(settings["port"] == device.PORT and 1 <= settings["max_trials"] <= 10
            and 1 <= settings["max_writes"] <= 10, "CONFIG", 2)
    if args.command == "init":
        out["next_actions"] = ["BUILD"]
        return
    with config.open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        trials = sorted(root.glob("trial-[0-9][0-9][0-9][0-9]"))
        if args.command == "build":
            number = len(trials)+1
            require(number <= settings["max_trials"], "TRIAL_LIMIT", 8)
            folder = root/f"trial-{number:04}"
            folder.mkdir()
            out.update(trial_id=number, artifacts=[str(folder)])
            save(folder/"variant.json", args.variant)
            with (ROOT/"setup.py").open() as build_lock:
                fcntl.flock(build_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                info, checks = build.build(folder, args.variant)
            out.update(info, checks=checks, next_actions=["PLAN"])
            require(not any(checks.values()), "BUILD_CHECK_FAILED", 4)
            return
        if args.command == "plan":
            matches = [p for p in trials if load(p/"variant.json") == args.variant]
            require(matches, "NO_BUILD", 2)
            folder = matches[-1]
            recovery = str(args.recovery.resolve()) if args.recovery else None
        else:
            require(len(args.plan_id) == 64 and all(c in "0123456789abcdef" for c in args.plan_id),
                    "PLAN_ID", 2)
            saved = load(root/(args.plan_id+".json"))
            require(identifier(saved) == args.plan_id, "INVALID_PLAN")
            folder = trials[saved["trial_id"]-1]
            recovery = saved["recovery"]
        out.update(trial_id=trials.index(folder)+1, artifacts=[str(folder)])
        manifest = load(folder/"manifest.json")
        logs = Path(tempfile.mkdtemp(dir=root, prefix="audit-"))
        run = Runner(logs)
        require(build.source(run) == manifest["source"], "SOURCE_CHANGED")
        for name, expected in manifest["files"].items():
            require(digest((folder/name).read_bytes()) == expected, "ARTIFACT_CHANGED")
        data = (folder/"firmware.bin").read_bytes()
        require(digest(data) == manifest["sha256"], "INPUT_CHANGED")
        known = Path(recovery).read_bytes() if recovery else None
        if recovery:
            build.body(known)
            run("dfu-suffix", "-c", recovery)
        remaining = settings["max_writes"] - len(list(root.glob("trial-*/write.json")))
        blocks = []
        if any(manifest["checks"].values()):
            blocks.append("BUILD_CHECK_FAILED")
        if not recovery:
            blocks.append("RECOVERY_REQUIRED")
        if remaining <= 0:
            blocks.append("WRITE_LIMIT")
        plan = dict(settings=settings, trial_id=out["trial_id"], variant=manifest["variant"],
                    manifest=identifier(manifest), sha256=manifest["sha256"],
                    body_sha256=manifest["body_sha256"], recovery=recovery,
                    recovery_sha256=digest(known) if recovery else None,
                    remaining_writes=remaining, blocked=blocks,
                    operations=["BOOTLOADER", "BACKUP", "WRITE_IF_DIFFERENT", "VERIFY",
                                "LEAVE_READ", "RETURN", "HID_VERSION"],
                    stop_on=["TARGET_CHANGE", "UNKNOWN_FIRMWARE", "TRANSFER_ERROR",
                             "MISMATCH", "TIMEOUT", "VERSION"])
        pid = identifier(plan)
        out.update(plan=plan, plan_id=pid, next_actions=["REVIEW"])
        if args.command == "plan":
            if not (root/(pid+".json")).exists():
                save(root/(pid+".json"), plan)
            return
        require(args.plan_id == pid, "STALE_PLAN")
        if not args.execute:
            out["status"] = "DRY_RUN"
            return
        require(args.allow_flash and not blocks, "EXECUTION_BLOCKED")
        with port_lock() as port:
            fcntl.flock(port, fcntl.LOCK_EX | fcntl.LOCK_NB)
            require(build.source(run) == manifest["source"], "SOURCE_CHANGED")
            execution = folder/"delivery"
            execution.mkdir()
            out["next_actions"] = ["MANUAL_REVIEW"]
            save(execution/"intent.json", plan)
            try:
                result = dfu.deliver(execution, Runner(execution), data, known, plan["variant"],
                                     lambda: save(folder/"write.json", pid))
                out.update(result, next_actions=["REVIEW"])
            except Exception as exc:
                save(execution/"failure.json", dict(error=str(exc), recovery="See docs/autotest/README.md"))
                raise
            save(execution/"result.json", result)


def port_lock():
    return os.fdopen(os.open("/tmp/hmk-1-4.lock", os.O_NOFOLLOW | os.O_CREAT | os.O_RDWR, 0o600), "r+")


def main():
    out = dict(schema_version=1, command=next(iter(sys.argv[1:]), None), session_id=None,
               trial_id=None, status="OK", reason_code=None, artifacts=[], next_actions=[])
    code = 0
    try:
        process(parse(), out)
    except (Stop, OSError, ValueError, KeyError, IndexError, TypeError) as exc:
        code = exc.code if isinstance(exc, Stop) else (5 if "MANUAL_REVIEW" in out["next_actions"] else 2)
        out.update(status="FAILED", reason_code=str(exc))
    print(json.dumps(out, indent=None if "--json" in sys.argv else 2))
    return code


if __name__ == "__main__":
    sys.exit(main())
