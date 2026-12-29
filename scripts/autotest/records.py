"""Read historical records without following recorded paths or executing argv."""
import json
from pathlib import Path
import re
import stat
import zipfile

from . import acquisition, build, dfu
from .conditions import normalize
from .common import Stop, digest, require


DELIVERY_CODES = {"DELIVERY_FAILURE", "MANIFEST", "PLAN", "MANIFEST_IDENTITY", "WRITE_RECORD",
                  "RAW_BACKUP", "RAW_VERIFY", "RAW_LEAVE", "RAW_WRITE", "TARGET", "BINARY",
                  "READBACK", "RECOVERY_HASH", "TRANSFER_ORDER", "LEAVE_74", "LEAVE_CONFIRMATION",
                  "VERSION"}


def identifier(value):
    return digest(json.dumps(value, sort_keys=True).encode())


def archive(path):
    try:
        with zipfile.ZipFile(path) as z:
            files = {}
            total = 0
            for entry in z.infolist():
                name = entry.filename.rstrip("/")
                total += entry.file_size
                require(len(files) < 4096 and total <= 64 << 20 and name not in files
                        and not stat.S_ISLNK(entry.external_attr >> 16)
                        and not re.search(r"\\|:|(^|/)\.{0,2}(/|$)", name), "UNSAFE_ZIP")
                files[name] = z.read(entry)
            for key, data in files.items():
                if key.split("/")[-1] == "hashes.json":
                    prefix = key[:-len("hashes.json")]
                    for filename, expected in json.loads(data).items():
                        require(prefix+filename in files and digest(files[prefix+filename]) == expected,
                                "ZIP_HASH")
            return files
    except (zipfile.BadZipFile, RuntimeError) as exc:
        raise Stop("INVALID_ZIP", 2) from exc


def read_trials(path):
    path = Path(path)
    if path.is_file():
        files = archive(path)
        roots = sorted(k[:-10] for k in files if k.split("/")[-1] == "phase.json")
        require(roots, "NO_TRIAL", 2)
        for root in roots:
            yield decode({k[len(root):]: v for k, v in files.items()
                          if k.startswith(root) and "/" not in k[len(root):]})
        return
    trial = path.parent if path.name == "delivery" else path
    folder = trial/"delivery" if (trial/"delivery").is_dir() else path
    require(folder.is_dir(), "NO_TRIAL", 2)
    files = {}
    for item in folder.iterdir():
        if item.suffix in (".json", ".log", ".argv", ".raw", ".bin", ".txt") and item.is_file():
            require(not item.is_symlink(), "UNSAFE_RECORD")
            files[item.name] = item.read_bytes()
    for name in ("manifest.json", "write.json", "firmware.bin"):
        item = trial/name
        if item.is_file() and not item.is_symlink():
            files[name] = item.read_bytes()
    for item in trial.parent.glob("*.json"):
        if re.fullmatch(r"[0-9a-f]{64}", item.stem) and not item.is_symlink():
            files[item.name] = item.read_bytes()
    yield decode(files)


def decode(files):
    issues = []

    def get(name):
        try:
            return json.loads(files.get(name, b"{}"))
        except (ValueError, UnicodeError):
            issues.append("INVALID_JSON")
            return {}

    intent, result = get("intent.json"), get("result.json")
    manifest = get("manifest.json")
    meta = get("measurement.json")
    shared = meta.get("exported") or "acquisition.json" in files or "hashes.json" in files
    if shared:
        hashes = get("hashes.json")
        required = {"measurement.json", "phase.json", "before.json", "after.json", "snapshot.txt",
                    "summary.json", "comparison.json", "handoff.json"}
        if meta.get("acquisition_version") or "acquisition.json" in files:
            required.add("acquisition.json")
        require(required <= hashes.keys() and all(k in files and digest(files[k]) == v
                                                 for k, v in hashes.items()), "ZIP_HASH")
    operations, transfers, enumerated = [], [], []
    for key in files:
        if not key.endswith(".argv"):
            continue
        prefix = key[:-5]
        args = get(key)
        if not isinstance(args, list) or not all(isinstance(a, str) for a in args):
            issues.append("BAD_ARGV")
            continue
        status = get(prefix+".json")
        log = files.get(prefix+".log", b"").decode(errors="replace")
        if args[-2:] == ["scripts.autotest.device", "list"] and status.get("rc") == 0:
            enumerated.append(status.get("end"))
        flags = [a for a in args if a in ("--mux-fault", "--mux-dma", "--mux-phase")]
        if flags:
            if len(flags) != 1 or not prefix.isdecimal():
                issues.append("AMBIGUOUS_COMMAND")
                continue
            label = "snapshot.txt" if flags[0] == "--mux-dma" else Path(args[-1]).name
            if ((flags[0] == "--mux-fault" and label not in ("before.json", "after.json"))
                    or (flags[0] == "--mux-phase" and label != "phase.json")):
                issues.append("AMBIGUOUS_COMMAND")
            operations.append((int(prefix), label, status, log))
        if args and args[0] == "dfu-util" and "-s" in args:
            transfers.append((prefix, args, status.get("rc"), log))
    operations.sort(key=lambda op: op[0])
    snapshot = files.get("snapshot.txt", b"").decode(errors="replace")
    match = None
    for _, label, _, log in operations:
        if label == "snapshot.txt":
            match = snapshot == log if "snapshot.txt" in files else bool(log.strip())
            snapshot = log
    diagnostics = {k: get(k+".json") for k in ("before", "after", "phase")}
    diagnostics["snapshot"] = {key: int(value) for key, value in re.findall(
        r"^\s*([a-z0-9_]+)\s*:\s*([0-9]+)\s*$", snapshot, re.M)}
    if not all(diagnostics.values()):
        issues.append("MISSING_DIAGNOSTIC")
    settings = intent.get("settings", {})
    wait = acquisition.seconds(meta.get("wait_seconds"))
    if enumerated and all(type(x) is int for x in enumerated) and operations:
        observed = (operations[0][0]-max(enumerated))/1e9
        if "wait_seconds" not in meta:
            wait = acquisition.seconds(observed)
        elif observed < 30 and transfers:
            issues.append("WAIT_SHORT")
    startup = meta.get("startup", "dfu_leave" if transfers else "unknown")
    if transfers and startup != "dfu_leave":
        issues.append("ACQUISITION_CONFLICT")
    conditions = normalize(meta.get("conditions", {}))
    if "conditions" in intent and normalize(intent["conditions"]) != conditions:
        issues.append("CONDITIONS_CONFLICT")
    history = acquisition.capture(operations, wait, match)
    if shared:
        if "acquisition.json" in files:
            history = get("acquisition.json")
            require(history.get("schema_version") == 1, "ACQUISITION_VERSION", 2)
            if (not meta.get("measurement_id") or history.get("measurement_id") != meta["measurement_id"]
                    or operations or transfers):
                issues.append("ACQUISITION_CONFLICT")
        else:
            issues.append("LEGACY_ARCHIVE")
        original = get("summary.json")
        if original.get("measurement_id") != meta.get("measurement_id"):
            issues.append("ACQUISITION_CONFLICT")
        for source in (history, original):
            if source.get("measurement") == "INVALID":
                issues.append("ORIGINAL_INVALID")
            elif source.get("measurement") != "VALID":
                issues.append("ORIGINAL_PARTIAL")
            if "conditions" in source and normalize(source["conditions"]) != conditions:
                issues.append("CONDITIONS_CONFLICT")
    acquisition.validate(history, wait, startup, issues)
    provenance = meta.get("measurement_id") or identifier([settings.get("session_id"),
                 intent.get("trial_id"), [a[0] for a in operations], diagnostics])
    delivery = result.get("delivery", meta.get("delivery", "UNKNOWN"))
    evidence = "recorded_only" if delivery.startswith("PASS") else "unknown"
    errors = []
    expected = intent.get("body_sha256") or meta.get("body_sha256")
    if "failure.json" in files:
        get("failure.json")
        errors.append("DELIVERY_FAILURE")
    if manifest and intent.get("manifest") and identifier(manifest) != intent["manifest"]:
        errors.append("MANIFEST")
    plan = get("write.json") or identifier(intent)
    if isinstance(plan, str) and plan+".json" in files and identifier(get(plan+".json")) != plan:
        errors.append("PLAN")
    if intent and manifest and (manifest.get("body_sha256") != expected or
                                manifest.get("sha256") != intent.get("sha256") or
                                manifest.get("variant") != intent.get("variant")):
        errors.append("MANIFEST_IDENTITY")
    if "write.json" in files and (not result.get("written") or plan != identifier(intent)):
        errors.append("WRITE_RECORD")
    initial = get("backup.target.json").get("initial")
    for key in ("backup", "verify", "leave", "write"):
        raw = files.get(key+".raw")
        info = get(key+".raw.json")
        if raw is not None and (len(raw) != info.get("size") or digest(raw) != info.get("sha256")):
            errors.append("RAW_"+key.upper())
        target = get(key+".target.json")
        if target and (target.get("initial") != initial or target.get("initial") != target.get("current") or
                       target.get("before") != target.get("after") or "failure" in target):
            errors.append("TARGET")
    if "full.bin" in files:
        try:
            app = build.body(files["full.bin"])
            if (digest(app) != expected or digest(files["full.bin"]) != intent.get("sha256")
                    or files.get("firmware.bin", files["full.bin"]) != files["full.bin"]):
                errors.append("BINARY")
            if all(k in files for k in ("verify.raw", "leave.raw", "backup.raw", "recovery.bin")):
                backup = files["backup.raw"]
                if (files["verify.raw"] != app or files["leave.raw"] != app
                        or len(backup) != build.LIMIT or not backup.startswith(build.body(files["recovery.bin"]))
                        or result.get("written") != (not backup.startswith(app))):
                    errors.append("READBACK")
                elif not shared and delivery.startswith("PASS"):
                    evidence = "verified"
            if digest(files.get("recovery.bin", b"")) != intent.get("recovery_sha256"):
                errors.append("RECOVERY_HASH")
            if transfers:
                sequence = sorted(transfers, key=lambda row: int(row[0]))
                expected_ops = ["-U"] + (["-D"] if result.get("written") else []) + ["-U", "-U"]
                if ([args[-2] for _,args,_,_ in sequence] != expected_ops or
                        any(rc != 0 for _,_,rc,_ in sequence[:-1]) or
                        sequence[-1][2] != (74 if delivery == "PASS_WITH_WARNING" else 0)):
                    errors.append("TRANSFER_ORDER")
            if delivery == "PASS_WITH_WARNING":
                progress = get("leave.progress.json")
                leaves = [(rc, log) for _, a, rc, log in transfers
                          if "-U" in a and f"0x08000000:{len(app)}:leave" in a]
                if (len(leaves) != 1 or leaves[0][0] != 74 or not dfu.known_leave(leaves[0][1], len(app))
                        or progress.get("rc") != 74 or progress.get("requested") != len(app)):
                    errors.append("LEAVE_74")
        except Stop:
            errors.append("BINARY")
    if delivery == "PASS_WITH_WARNING" and "full.bin" in files and (
            issues or wait is None or wait < 30):
        errors.append("LEAVE_CONFIRMATION")
    if shared:
        errors.extend(k for k in original.get("reason_codes", {}).get("delivery", [])
                      if k in DELIVERY_CODES)
    if errors:
        delivery, evidence = "FAIL", "unknown"
    compiled = manifest.get("compiled", {})
    fingerprint = (identifier([compiled.get("env"), compiled.get("linker"), manifest.get("source", {}).get("head")])
                   if compiled else meta.get("build_fingerprint"))
    return dict(**diagnostics, build_fingerprint=fingerprint, issues=issues, delivery=delivery, delivery_errors=errors,
                verification=evidence, written=result.get("written", meta.get("written")),
                measurement_id=provenance, execution_id=meta.get("execution_id"),
                session_id=settings.get("session_id", meta.get("session_id")),
                trial_id=meta.get("trial_id", intent.get("trial_id")),
                body_sha256=expected, sha256=intent.get("sha256", meta.get("sha256")),
                variant=intent.get("variant", meta.get("variant")), port=settings.get("port", meta.get("port")),
                startup=startup, acquisition=history,
                build_kind=meta.get("build_kind", "local" if manifest.get("compiled") else "unknown"),
                conditions=conditions, wait_seconds=wait)
