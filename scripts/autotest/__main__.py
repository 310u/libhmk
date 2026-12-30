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

from scripts.ms_os_20 import normalize as normalize_guid
from .conditions import FIELDS, normalize
from . import build, device, reuse, session
from .common import ROOT, Runner, Stop, digest, require, save


class Parser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, allow_abbrev=False, **kwargs)

    def error(self, message):
        raise Stop(message, 2)


def parse(argv=None):
    parser = Parser()
    subs = parser.add_subparsers(dest="command", required=True)
    for name in ("doctor", "init", "build", "plan", "run", "status", "analyze", "compare", "export", "measure"):
        sub = subs.add_parser(name)
        sub.add_argument("--json", action="store_true")
        if name not in ("doctor", "compare"):
            sub.add_argument("--session", type=Path, required=True)
        if name in ("analyze", "compare"):
            sub.add_argument("--gate", action="store_true")
        if name in ("analyze", "export"):
            sub.add_argument("--trial", type=int, required=True)
        if name == "compare":
            sub.add_argument("--baseline", type=Path, required=True)
            sub.add_argument("--trial", type=Path, required=True, action="append")
            sub.add_argument("--change")
        if name == "export":
            sub.add_argument("--output", type=Path, required=True)
        if name == "init":
            sub.add_argument("--port", choices=[device.PORT], required=True)
            for limit in ("trials", "writes"):
                sub.add_argument("--max-"+limit, type=int, choices=range(int(limit == "trials"), 11), default=10)
        if name in ("build", "plan", "measure"):
            sub.add_argument("--variant", choices=["off", "on"], required=True)
        if name in ("plan", "measure"):
            for field in FIELDS:
                sub.add_argument("--"+field, action="append")
        if name == "build":
            source = sub.add_mutually_exclusive_group()
            source.add_argument("--reuse-build", type=Path)
            source.add_argument("--ms-os-20-guid", type=normalize_guid, action="append")
        if name == "measure":
            sub.add_argument("--startup", choices=["already_running"], required=True)
            sub.add_argument("--execute", action="store_true")
        if name in ("plan", "run"):
            sub.add_argument("--no-write", action="store_true")
        if name == "plan":
            sub.add_argument("--recovery", type=Path)
            sub.add_argument("--repeat", type=int, choices=range(1,11), default=1)
            sub.add_argument("--startup", choices=["dfu_leave"], default="dfu_leave")
            sub.add_argument("--continue-on-performance-fail", action="store_true")
        if name == "run":
            sub.add_argument("--plan-id", required=True)
            sub.add_argument("--execute", action="store_true")
            sub.add_argument("--allow-flash", action="store_true")
    args = parser.parse_args(argv)
    if args.command == "build" and args.ms_os_20_guid:
        require(len(args.ms_os_20_guid) == 1, "DUPLICATE_GUID", 2)
        args.ms_os_20_guid = args.ms_os_20_guid[0]
    if args.command in ("plan", "measure"):
        values = {k: getattr(args, k) for k in FIELDS if getattr(args, k)}
        require(all(len(v) == 1 for v in values.values()), "DUPLICATE_CONDITION", 2)
        args.conditions = normalize({k: v[0] for k, v in values.items()})
    if args.command == "run" and args.allow_flash and args.no_write:
        parser.error("CONFLICTING_PERMISSIONS")
    return args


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
    if args.command in ("analyze", "status", "compare", "export"):
        from . import offline
        return offline.process(args, out)
    if args.command == "doctor":
        return doctor(out)
    root = args.session.resolve()
    require(not root.is_relative_to(ROOT), "EXTERNAL_SESSION_REQUIRED", 2)
    config = root/"session.json"
    if args.command == "init":
        root.mkdir(parents=True, mode=0o700)
        save(config, dict(session_id=uuid.uuid4().hex, port=args.port,
                          max_trials=args.max_trials, max_writes=args.max_writes,
                          **getattr(args, "binding", {})))
        save(root/"limits.json", load(config))
    settings = load(config)
    if settings.get("campaign_id"):
        require(reuse.overlay.get() is not None, "CAMPAIGN_ONLY", 8)
    if (root/"limits.json").exists():
        require(load(root/"limits.json") == settings, "LIMITS_CHANGED")
    out["session_id"] = settings["session_id"]
    require(settings["port"] == device.PORT and 1 <= settings["max_trials"] <= 10
            and 0 <= settings["max_writes"] <= 10, "CONFIG", 2)
    if args.command == "init":
        out["next_actions"] = ["BUILD"]
        return
    with config.open() as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        trials = sorted(root.glob("trial-[0-9][0-9][0-9][0-9]"))
        if args.command == "measure":
            out.update(conditions=args.conditions, operations=["FAULT", "DMA", "FAULT", "PHASE"], startup=args.startup)
            if not args.execute:
                out["status"] = "DRY_RUN"
                return
            from .measure import acquire
            session.check_idle(root)
            require(len(trials) < settings["max_trials"], "TRIAL_LIMIT", 8)
            with port_lock() as port:
                fcntl.flock(port, fcntl.LOCK_EX | fcntl.LOCK_NB)
                out.update(trial_id=len(trials)+1, measurement_id=uuid.uuid4().hex,
                           written=False, delivery="NOT_APPLICABLE")
                request = session.start(root, out, dict(variant=args.variant, startup=args.startup,
                                                        conditions=args.conditions))
                folder = root/f"trial-{len(trials)+1:04}"
                folder.mkdir()
                save(folder/"variant.json", args.variant)
                delivery = folder/"delivery"
                delivery.mkdir()
                out["artifacts"] = [str(folder)]
                context = dict(conditions=args.conditions, measurement_id=out["measurement_id"],
                               session_id=settings["session_id"], trial_id=out["trial_id"],
                               execution_id=out["execution_id"], port=settings["port"])
                save(delivery/"intent.json", dict(settings=settings, conditions=args.conditions, variant=args.variant, trial_id=len(trials)+1))
                try:
                    out.update(acquire(delivery, Runner(delivery, 6), args.variant, args.startup, context))
                    save(delivery/"result.json", dict(delivery="NOT_APPLICABLE", written=False))
                    session.finish(root, request, out, "MEASURED", measurement_id=out["measurement_id"])
                except Exception as exc:
                    save(delivery/"failure.json", dict(error=str(exc)))
                    out.update(status="FAILED", reason_code=str(exc))
                    session.finish(root, request, out, "STOPPED", stop_reason=str(exc))
                    raise
                return
        if args.command == "build":
            session.check_idle(root)
            number = len(trials)+1
            require(number <= settings["max_trials"], "TRIAL_LIMIT", 8)
            folder = root/f"trial-{number:04}"
            folder.mkdir()
            out.update(trial_id=number, artifacts=[str(folder)])
            save(folder/"variant.json", args.variant)
            with (ROOT/"setup.py").open() as build_lock:
                fcntl.flock(build_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                if args.reuse_build:
                    info, checks = reuse.reuse(args.reuse_build, folder, args.variant)
                else:
                    info, checks = build.build(folder, args.variant, args.ms_os_20_guid)
            out.update(info, checks=checks, next_actions=["PLAN"])
            require(not any(checks.values()), "BUILD_CHECK_FAILED", 4)
            return
        if not settings["max_writes"]:
            require(args.no_write, "NO_WRITE_REQUIRED")
        if args.command == "plan":
            require(args.no_write or (args.repeat == 1 and not args.continue_on_performance_fail),
                    "REPEAT_REQUIRES_NO_WRITE", 2)
            matches = [p for p in trials if (p/"manifest.json").is_file() and load(p/"variant.json") == args.variant]
            require(matches, "NO_BUILD", 2)
            folder = matches[-1]
            recovery = str(args.recovery.resolve()) if args.recovery else None
        else:
            require(len(args.plan_id) == 64 and all(c in "0123456789abcdef" for c in args.plan_id),
                    "PLAN_ID", 2)
            saved = load(root/(args.plan_id+".json"))
            require(identifier(saved) == args.plan_id, "INVALID_PLAN")
            require("conditions" in saved, "RECREATE_PLAN", 2)
            args.conditions = normalize(saved["conditions"])
            require(1 <= saved["trial_id"] <= len(trials), "STALE_PLAN")
            folder = trials[saved["trial_id"]-1]
            require(saved.get("no_write", False) == args.no_write, "PERMISSION_MISMATCH")
            recovery = saved["recovery"]
        out.update(trial_id=trials.index(folder)+1, artifacts=[str(folder)])
        repeat = args.repeat if args.command == "plan" else saved.get("repeat", 1)
        allow_failure = (args.continue_on_performance_fail if args.command == "plan"
                         else saved.get("continue_on_performance_fail", False))
        require(type(repeat) is int and 1 <= repeat <= 10 and (args.no_write or repeat == 1),
                "INVALID_REPEAT", 2)
        if (folder/"delivery").exists():
            result = folder/"delivery/result.json"
            out["previous_execution"] = load(result) if result.is_file() else {"stage":"INTERRUPTED"}
            out["blocked"] = ["STALE_PLAN"]
            if len(list(root.glob("trial-????/write.json"))) >= settings["max_writes"] and not args.no_write:
                out["blocked"].append("WRITE_LIMIT")
            if args.command == "run" and args.execute:
                out["execution_id"] = uuid.uuid4().hex
                session.event(root, out["execution_id"], "REJECTED", blocked=out["blocked"])
            raise Stop("STALE_PLAN")
        require(len(trials)+repeat-1 <= settings["max_trials"], "TRIAL_LIMIT", 8)
        manifest = load(reuse.safe(folder, "manifest.json"))
        require(load(folder/"variant.json") == manifest["variant"], "VARIANT")
        logs = Path(tempfile.mkdtemp(dir=root, prefix="audit-"))
        run = Runner(logs)
        reuse.verify(folder, manifest, run)
        data = (folder/"firmware.bin").read_bytes()
        require(digest(data) == manifest["sha256"], "INPUT_CHANGED")
        if args.no_write:
            require(not recovery, "READ_ONLY_USES_TARGET")
        known = data if args.no_write else Path(recovery).read_bytes() if recovery else None
        if recovery:
            build.body(known)
            run("dfu-suffix", "-c", recovery)
        remaining = settings["max_writes"] - len(list(root.glob("trial-*/write.json")))
        blocks = []
        if (any(manifest["checks"].values()) or
                (manifest.get("isolation") and set(manifest["checks"]) != reuse.CHECKS)):
            blocks.append("BUILD_CHECK_FAILED")
        if not recovery and not args.no_write:
            blocks.append("RECOVERY_REQUIRED")
        if remaining <= 0 and not args.no_write:
            blocks.append("WRITE_LIMIT")
        plan = dict(settings=settings, trial_id=out["trial_id"], variant=manifest["variant"],
                    guid_mode=manifest["guid_mode"], ms_os_20_guid=manifest["ms_os_20_guid"],
                    manifest=identifier(manifest), sha256=manifest["sha256"],
                    body_sha256=manifest["body_sha256"], recovery=recovery,
                    recovery_sha256=digest(known) if recovery else None,
                    remaining_writes=remaining, blocked=blocks,
                    operations=["BOOTLOADER", "BACKUP", "WRITE_IF_DIFFERENT", "VERIFY",
                                "LEAVE_READ", "RETURN", "HID_VERSION"],
                    stop_on=["TARGET_CHANGE", "UNKNOWN_FIRMWARE", "TRANSFER_ERROR",
                             "MISMATCH", "TIMEOUT", "VERSION"])
        plan.update(conditions=args.conditions, no_write=args.no_write, reboot=True, repeat=repeat, startup="dfu_leave",
                    continue_on_performance_fail=allow_failure, reserved=len(trials),
                    generated_policy="isolated" if manifest.get("isolation") else "legacy")
        if args.no_write:
            plan["operations"].remove("WRITE_IF_DIFFERENT")
            plan["recovery_sha256"] = digest(data)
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
        require((args.allow_flash or args.no_write) and not blocks, "EXECUTION_BLOCKED")
        with port_lock() as port:
            fcntl.flock(port, fcntl.LOCK_EX | fcntl.LOCK_NB)
            with (ROOT/"setup.py").open() as build_lock:
                fcntl.flock(build_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                session.execute(root, folder, plan, pid, manifest, data, known, run, Runner, out)


def port_lock():
    return os.fdopen(os.open("/tmp/hmk-1-4.lock", os.O_NOFOLLOW | os.O_CREAT | os.O_RDWR, 0o600), "r+")


def main():
    out = dict(schema_version=1, command=next(iter(sys.argv[1:]), None), session_id=None,
               execution_id=None, measurement_id=None, stage=None, trial_id=None, status="OK", reason_code=None, artifacts=[], next_actions=[])
    code = 0
    try:
        if out["command"] == "loop":
            from . import loop
            out.update(campaign_id=None,candidate_id=None,plan_id=None,decision=None,
                       remaining=None,stop_reason=None)
            code = loop.process(loop.arguments(Parser(),sys.argv[2:]),out)
        else:
            code = process(parse(), out) or 0
    except BlockingIOError:
        code = 3
        out.update(status="FAILED", reason_code="BUSY")
    except (Stop, OSError, ValueError, KeyError, IndexError, TypeError, AttributeError, RuntimeError) as exc:
        code = exc.code if isinstance(exc, Stop) else (5 if "MANUAL_REVIEW" in out["next_actions"] else 2)
        out.update(status="FAILED", reason_code=str(exc))
    if out["command"] == "loop" and code == 8:
        out.update(stop_reason=out["stop_reason"] or out["reason_code"], next_actions=["HUMAN_REVIEW"])
        if out["reason_code"]=="MANUAL_REVIEW":
            out["state"]="MANUAL_REVIEW"
    print(json.dumps(out, indent=None if "--json" in sys.argv else 2))
    return code


if __name__ == "__main__":
    sys.exit(main())
