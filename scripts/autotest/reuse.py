"""Isolated build inputs. Never install generated files into the checkout."""
from contextvars import ContextVar
import json
import os
from pathlib import Path
import re
import shutil
import tempfile

from . import build, guid
from .common import ROOT, Runner, digest, require, save
from .records import identifier

overlay = ContextVar("candidate_overlay", default=None)

CHECKS = {"python_tests", "native_tests", "check_memory_budget", "summarize_stack_usage"}


def safe(root, name):
    path = root/name
    require(not Path(name).is_absolute() and ".." not in Path(name).parts and
            path.resolve() == path and path.is_file(), "UNSAFE_ARTIFACT")
    return path


def isolate(work, before):
    """Only project files, tests and local dependency cache, never old build output."""
    names = set(before["candidates"]) | set(before["inputs"]) | {"setup.py"}
    for sub in ("test", "scripts/fixtures", "keyboards"):
        names.update(p.relative_to(ROOT).as_posix() for p in (ROOT/sub).rglob("*")
                     if p.is_file() and p.suffix.lower() in build._INPUT_TYPES | {".txt"})
    for name in sorted(names - set(build._GENERATED)):
        file = safe(ROOT, name)
        target = work/name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(file, target)
        if name in before["candidates"]:
            require(build.input_digest(target) == before["candidates"][name], "SOURCE_CHANGED")
    for name, content in (overlay.get() or {}).items():
        safe(work,name).write_bytes(content)
    cache = ROOT/".pio/libdeps"
    if cache.is_dir():
        require(not any(p.is_symlink() for p in cache.rglob("*")), "UNSAFE_DEPENDENCY")
        shutil.copytree(cache, work/".pio/libdeps")


def shared():
    return {name:build.input_digest(ROOT/name) if os.path.lexists(ROOT/name) else None
            for name in build._GENERATED}


def verify(folder, manifest, run):
    if "candidate_overlay" in manifest:
        require(overlay.get() is not None and manifest["candidate_overlay"] ==
                {name:digest(data) for name,data in overlay.get().items()}, "CAMPAIGN_ONLY", 8)
    require({"guid_mode", "ms_os_20_guid", "guid_offset"} <= manifest.keys()
            and {"guid.json", "firmware.bin", "metadata.h"} <= manifest["files"].keys(), "REBUILD_REQUIRED")
    require(build.source(run) == manifest["source"] and manifest.get("compiled"), "SOURCE_CHANGED")
    require(json.loads(safe(folder, "manifest.json").read_text()) == manifest, "MANIFEST_CHANGED")
    for name, expected in manifest["files"].items():
        require(digest(safe(folder, name).read_bytes()) == expected, "ARTIFACT_CHANGED")
    if manifest.get("isolation") == 1:
        require(shared() == manifest["shared"], "SOURCE_CHANGED")
        require(build.compiled(manifest["variant"], folder/"workspace") == manifest["compiled"],
                "SOURCE_CHANGED")
        for name, expected in manifest["compiled"]["dependencies"].items():
            if name not in build._GENERATED:
                inputs = overlay.get() or {}
                original = digest(inputs[name]) if name in inputs else build.input_digest(ROOT/name)
                require(original == expected, "SOURCE_CHANGED")
    else:
        require(build.compiled(manifest["variant"]) == manifest["compiled"], "SOURCE_CHANGED")

    request = json.loads(safe(folder, "guid.json").read_text())
    data = safe(folder, "firmware.bin").read_bytes()
    app = build.body(data)
    require(digest(data) == manifest["sha256"] and digest(app) == manifest["body_sha256"], "INPUT_CHANGED")
    require(request["generated"] == manifest["setup_generated"]
            and build.input_digest(folder/"metadata.h") == manifest["compiled"]["generated"]["include/metadata.h"],
            "GUID_ARTIFACT_CHANGED")
    actual = guid.provenance(app, safe(folder, "metadata.h"), request)
    require(all(manifest[k] == v for k, v in actual.items()), "GUID_PROVENANCE")
    return actual


def copy_artifacts(source, folder, manifest):
    for name, expected in manifest["files"].items():
        path = safe(source, name)
        if name == "variant.json":
            require(build.input_digest(folder/name) == expected == build.input_digest(path)
                    and json.loads(path.read_text()) == manifest["variant"], "VARIANT")
            continue
        require(re.fullmatch(r"(?:[0-9]+\.(?:argv|log|json)|firmware\.(?:bin|elf)|elf\.raw|"
                             r"guid\.json|platformio\.ini|metadata\.h|board_def\.h|rgb_coords\.h|at32f405xc\.ld|workspace/.+)", name),
                "UNEXPECTED_ARTIFACT")
        dest = folder/name
        dest.parent.mkdir(parents=True, exist_ok=True)
        with dest.open("xb") as stream:
            stream.write(path.read_bytes())
        require(build.input_digest(dest) == expected, "ARTIFACT_CHANGED")
    save(folder/"manifest.json", manifest)


def reuse(source, folder, variant):
    source = source.absolute()
    require(source.resolve() == source and re.fullmatch("trial-[0-9]{4}", source.name), "UNSAFE_TRIAL")
    manifest = json.loads(safe(source, "manifest.json").read_text())
    require(manifest.get("isolation") == 1 and manifest["compiled"]["version"] == 2,
            "REBUILD_REQUIRED")
    require("guid.json" in manifest["files"] and "guid_mode" in manifest, "REBUILD_REQUIRED")
    require(manifest["variant"] == variant and manifest["compiled"]["env"] == build.target(variant),
            "VARIANT")
    require(CHECKS == manifest["checks"].keys() and all(type(v) is int and v == 0
            for v in manifest["checks"].values()), "BUILD_CHECK_FAILED", 4)
    require({"firmware.bin", "firmware.elf", "platformio.ini", "metadata.h", "board_def.h",
             "rgb_coords.h", "at32f405xc.ld", "elf.raw"} <= manifest["files"].keys(), "MISSING_ARTIFACT")
    session = json.loads(safe(source.parent, "session.json").read_text())
    trusted = False
    for item in source.parent.glob("*.json"):
        if not re.fullmatch("[0-9a-f]{64}", item.stem):
            continue
        plan = json.loads(safe(source.parent, item.name).read_text())
        if (identifier(plan) == item.stem and plan.get("manifest") == identifier(manifest)
                and plan.get("variant") == variant and plan.get("blocked") == []
                and plan.get("guid_mode") == manifest["guid_mode"]
                and plan.get("ms_os_20_guid") == manifest["ms_os_20_guid"]
                and plan["trial_id"] == int(source.name[-4:]) and plan["settings"] == session
                and plan["sha256"] == manifest["sha256"] and plan["body_sha256"] == manifest["body_sha256"]):
            trusted = True
            break
    require(trusted, "NO_VERIFIED_PLAN")
    audit = Path(tempfile.mkdtemp(dir=folder, prefix="reuse-"))
    run = Runner(audit)
    provenance = verify(source, manifest, run)
    for name in ("firmware.elf", "firmware.bin", "platformio.ini"):
        shutil.copyfile(source/name, audit/name)
    info = build.inspect(audit, variant, run) | provenance
    require(all(manifest[k] == v for k,v in info.items()), "ARTIFACT_CHANGED")
    copy_artifacts(source, folder, manifest)
    verify(folder, manifest, run)
    save(folder/"origin.json", dict(session_id=session["session_id"], manifest=identifier(manifest)))
    return info, manifest["checks"]
