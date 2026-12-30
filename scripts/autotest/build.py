import configparser
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import zlib

from . import guid
from .common import ROOT, Runner, Stop, digest, require, save

BASE = 0x08000000
LIMIT = 184 * 1024
KB = "mochiko40he"
ENV = KB + "_matrix_16k_hw_dma_mux_diag1"
TOOLS = Path.home() / ".platformio/packages/toolchain-gccarmnoneeabi/bin"


def body(data):
    n = len(data) - 16
    require(0 < n and (n + 2047) // 2048 * 2048 <= LIMIT, "APP_RANGE")
    expected = struct.pack("<4H3sBI", 65535, 0xdf11, 0x2e3c, 256, b"UFD", 16,
                           zlib.crc32(data[:-4]) ^ 0xffffffff)
    require(data[-16:] == expected, "INVALID_SUFFIX")
    sp, reset = struct.unpack_from("<II", data)
    require(n >= 8 and sp == 0x200197fc and reset & 1 and BASE <= reset < BASE+n,
            "VECTOR")
    return data[:n]


_INPUT_DIRS = {"src", "include", "hardware", "keyboards", "linker", "scripts",
               "lib", "boards", "test"}
_INPUT_TYPES = {".c", ".cc", ".cpp", ".cxx", ".c++", ".s", ".asm", ".h", ".hh",
                ".hpp", ".hxx", ".inc", ".inl", ".ipp", ".ld", ".lds", ".a", ".o",
                ".py", ".json", ".ini", ".tcc"}


def input_digest(file):
    try:
        require(file.resolve(strict=True) == file and file.is_file(), "SOURCE_CHANGED")
        return digest(file.read_bytes())
    except (OSError, RuntimeError) as exc:
        raise Stop("SOURCE_CHANGED") from exc


def untracked_inputs(raw):
    require(not raw or raw.endswith(b"\0"), "SOURCE_CHANGED")
    inputs = {}
    for encoded in sorted(raw.split(b"\0")[:-1]):
        name = os.fsdecode(encoded)
        path = Path(name)
        require(path.parts and not path.is_absolute() and ".." not in path.parts,
                "SOURCE_CHANGED")
        if any(part in (".pio", ".venv", "venv", "__pycache__") for part in path.parts):
            continue
        if path.parts[0] not in _INPUT_DIRS and not (
                len(path.parts) == 1 and path.suffix.lower() in {".py", ".h", ".ld"}):
            continue
        if path.suffix.lower() in {".log", ".zip", ".txt", ".md", ".pyc"}:
            continue
        if path.suffix.lower() == ".json" and path.parts[0] not in {"boards", "lib"}:
            if path.name != "keyboard.json" and path.parts[:2] != ("scripts", "schema"):
                continue
        require(path.suffix.lower() in _INPUT_TYPES and not name.endswith("/"), "SOURCE_CHANGED")
        inputs[name] = input_digest(ROOT / path)
    return inputs


_GENERATED = ("platformio.ini", "include/metadata.h", "include/rgb_coords.h",
              f"keyboards/{KB}/board_def.h")
_LINKER = "linker/at32f405xc.ld"
_PROJECT = ("src", "include", "hardware", f"keyboards/{KB}", "lib", "linker", "scripts", "boards")


def candidates():
    """Catch additions even when Git ignores them or there is no previous object."""
    result = {}
    for directory in _PROJECT:
        root = ROOT / directory
        require(not root.is_symlink(), "SOURCE_CHANGED")
        if not root.exists():
            continue
        require(root.is_dir() and root.resolve() == root, "SOURCE_CHANGED")
        for parent, dirs, files in os.walk(root, onerror=walk_error):
            for sub in dirs:
                require(not (Path(parent)/sub).is_symlink(), "SOURCE_CHANGED")
            for name in files:
                file = Path(parent)/name
                key = file.relative_to(ROOT).as_posix()
                if key in _GENERATED or file.suffix.lower() not in _INPUT_TYPES:
                    continue
                if file.suffix.lower() == ".json" and not (
                        name == "keyboard.json" or key.startswith(("scripts/schema/", "boards/", "lib/"))):
                    continue
                result[key] = input_digest(file)
    return dict(sorted(result.items()))


def walk_error(exc):
    raise Stop("SOURCE_CHANGED") from exc


def generated(root):
    return {name: input_digest(root/name) for name in _GENERATED}


def dependencies(env, root):
    """GCC -save-temps=obj emits line markers next to each project object."""
    output = root/".pio/build"/env
    objects = sorted((output/"src").rglob("*.o"))
    require(objects, "SOURCE_CHANGED")
    names = set()
    for obj in objects:
        streams = [p for p in (obj.with_suffix(".i"), obj.with_suffix(".ii")) if p.is_file()]
        require(len(streams) == 1 and streams[0].resolve() == streams[0], "SOURCE_CHANGED")
        first = True
        try:
            with streams[0].open("rb") as stream:
                for line in stream:
                    if not line.startswith(b"# "):
                        continue
                    marker = re.fullmatch(rb'# [0-9]+ "([^"\\]+)"(?: [1-4])*\s*', line)
                    require(marker, "SOURCE_CHANGED")
                    name = os.fsdecode(marker[1])
                    if first:
                        require(Path(name).suffix.lower() in {".c", ".cc", ".cpp", ".cxx"}
                                and (root/name).with_suffix(".o") == root/obj.relative_to(output),
                                "SOURCE_CHANGED")
                        first = False
                    if name not in ("<built-in>", "<command-line>"):
                        names.add(name)
        except OSError as exc:
            raise Stop("SOURCE_CHANGED") from exc
        require(not first, "SOURCE_CHANGED")

    project = {}
    for name in sorted(names):
        original = root/name
        file = Path(os.path.abspath(original))
        require(original.resolve() == file, "SOURCE_CHANGED")
        if file.is_relative_to(TOOLS.parents[1]) or file.is_relative_to(root/".pio/libdeps"/env):
            continue
        require(any(file.is_relative_to(root/d) for d in _PROJECT), "SOURCE_CHANGED")
        project[file.relative_to(root).as_posix()] = input_digest(file)
    require(all(name in project for name in _GENERATED[1:]), "SOURCE_CHANGED")
    return project


def compiled(variant, root=None):
    root = root or ROOT
    env = target(variant)
    return dict(version=2, env=env, generated=generated(root), linker={_LINKER: input_digest(root/_LINKER)},
                dependencies=dependencies(env, root))


def source(run):
    state = {name: digest(run("git", *cmd, binary=True)[1]) for name, cmd in (
        ("head", ["rev-parse", "HEAD"]), ("status", ["status", "--porcelain"]),
        ("diff", ["diff", "--binary", "HEAD"]))}
    raw = run("git", "ls-files", "-z", "--others", "--exclude-standard", binary=True)[1]
    state["untracked"] = digest(raw)
    state["candidates"] = candidates()
    state["inputs"] = untracked_inputs(raw)
    state["cli"] = {p.name: input_digest(p) for p in sorted(Path(__file__).parent.glob("*.py"))}
    return state


def inspect(folder, variant, run):
    elf = folder / "firmware.elf"
    binary = folder / "firmware.bin"
    data = binary.read_bytes()
    app = body(data)
    run("dfu-suffix", "-c", binary)
    config = configparser.ConfigParser(interpolation=None)
    config.read(folder / "platformio.ini")
    section = config["env:" + target(variant)]
    require(section["board"] == "genericAT32F405RCT7" and
            section["board_build.ldscript"] == "linker/at32f405xc.ld" and
            ("-DHMK_MUX_DIAG1_POST_A2=1" in section["build_flags"]) == (variant == "on"),
            "BOARD")
    header = elf.read_bytes()[:52]
    require(header[:6] == b"\x7fELF\x01\x01" and header[18:20] == b"\x28\0"
            and header[24:28] == app[4:8], "ARM_ENTRY")
    nm = run(TOOLS / "arm-none-eabi-nm", elf)[1]
    for key, value in (("WL_BASE_ADDRESS", LIMIT), ("FLASH_SIZE", 262144),
                       ("BASE_ADDR", BASE)):
        require(re.search(rf"^{value:08x} [Aa] {key}$", nm, re.M), key)
    sections = run(TOOLS / "arm-none-eabi-objdump", "-h", elf)[1]
    loads = re.findall(r"^\s*\d+\s+\S+\s+(\w+)\s+\w+\s+(\w+).*\n.*\bLOAD\b", sections, re.M)
    require(loads and min(int(a,16) for _,a in loads) == BASE and
            all(BASE <= int(a,16) <= BASE+len(app)-int(s,16) for s,a in loads), "LOAD")
    raw = folder / "elf.raw"
    run(TOOLS / "arm-none-eabi-objcopy", "-O", "binary", elf, raw)
    require(raw.read_bytes() == app, "ELF_MISMATCH")
    return dict(size=len(data), sha256=digest(data), body_size=len(app), body_sha256=digest(app))


def target(variant):
    return ENV + ("_post_a2" if variant == "on" else "")


def build(folder, variant, requested=None):
    from .reuse import isolate, shared, overlay
    audit = Runner(folder, 4)
    before = source(audit)
    original = shared()
    work = folder/"workspace"
    isolate(work, before)
    run = Runner(folder, 4, cwd=work)
    env = target(variant)
    output = work / ".pio/build" / env
    with guid.generation(work, KB, requested):
        request = compile_firmware(work, env, output, requested, audit, before, run)
        actual, checks = collect(folder, variant, work, output, request, run)
    setup_inputs = request["generated"]
    info = inspect(folder, variant, run)
    app = body((folder/"firmware.bin").read_bytes())
    info.update(guid.provenance(app, folder/"metadata.h", request))
    require(input_digest(folder/"metadata.h") == actual["generated"]["include/metadata.h"],
            "GUID_ARTIFACT_CHANGED", 4)
    require(actual == compiled(variant, work), "SOURCE_CHANGED")
    require(before == source(audit), "SOURCE_CHANGED")
    require(original == shared(), "SOURCE_CHANGED")
    files = [p for p in folder.iterdir() if p.is_file()]
    files += [work/name for name in set(actual["dependencies"]) | set(_GENERATED) | {_LINKER}]
    files += [p for p in (output/"src").rglob("*") if p.suffix in (".i", ".ii", ".o")]
    hashes = {p.relative_to(folder).as_posix(): input_digest(p) for p in files}
    if overlay.get() is not None:
        info["candidate_overlay"] = {name:digest(data) for name,data in overlay.get().items()}
    save(folder/"manifest.json", dict(variant=variant, isolation=1, shared=original, source=before, checks=checks,
                                      compiled=actual, setup_generated=setup_inputs,
                                      files=hashes, **info))
    return info, checks


def compile_firmware(work, env, output, requested, audit, before, run):
    run(sys.executable, "setup.py", "-k", KB, env=dict(os.environ, LIBHMK_STACK_USAGE="1"))
    setup = guid.header(work/"include/metadata.h")
    require(requested is None or setup == requested, "GUID_SETUP_MISMATCH", 4)
    setup_inputs = generated(work)
    require(before == source(audit), "SOURCE_CHANGED")
    run("pio", "--version")
    run(TOOLS / "arm-none-eabi-gcc", "--version")
    run("pio", "run", "-e", env, "-t", "clean", timeout=180)
    require(not (output / "firmware.bin").exists(), "STALE", 4)
    run("pio", "run", "-e", env, "-v", timeout=600)
    final = guid.header(work/"include/metadata.h")
    require(requested is None or final == requested, "GUID_FINAL_MISMATCH", 4)
    return dict(requested=requested, setup=setup, generated=setup_inputs)


def collect(folder, variant, work, output, request, run):
    save(folder/"guid.json", request)
    setup_inputs = request["generated"]
    actual = compiled(variant, work)
    # The PlatformIO pre-scripts regenerate metadata (including its GUID) and RGB.
    for name in ("platformio.ini", _GENERATED[-1]):
        require(setup_inputs[name] == actual["generated"][name], "SOURCE_CHANGED")
    for path in (output/"firmware.bin", output/"firmware.elf", work/"platformio.ini",
                 *(work/name for name in _GENERATED[1:]), work/_LINKER):
        shutil.copyfile(path, folder/path.name)
    checks = {
        "python_tests": run(sys.executable, "-m", "unittest", "discover", "-s", "scripts",
                            "-p", "test*.py", "-v", timeout=300, check=False)[0],
        "native_tests": run("pio", "test", timeout=600, check=False)[0],
    }
    for script, flag, path in (("check_memory_budget", "--elf", folder/"firmware.elf"),
                               ("summarize_stack_usage", "--build-dir", output)):
        checks[script] = run(sys.executable, f"scripts/{script}.py", "--keyboard", KB,
                             flag, path, check=False)[0]
    return actual, checks
