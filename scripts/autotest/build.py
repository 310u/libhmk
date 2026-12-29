import configparser
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import zlib

from .common import ROOT, Runner, digest, require, save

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


def source(run):
    state = {name: digest(run("git", *cmd)[1].encode()) for name, cmd in (
        ("head", ["rev-parse", "HEAD"]), ("status", ["status", "--porcelain"]),
        ("diff", ["diff", "--binary", "HEAD"]),
        ("untracked", ["ls-files", "--others", "--exclude-standard"]))}

    state["cli"] = {p.name: digest(p.read_bytes()) for p in Path(__file__).parent.glob("*.py")}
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


def build(folder, variant):
    run = Runner(folder, 4)
    before = source(run)
    env = target(variant)
    output = ROOT / ".pio/build" / env
    run(sys.executable, "setup.py", "-k", KB, env=dict(os.environ, LIBHMK_STACK_USAGE="1"))
    run("pio", "--version")
    run(TOOLS / "arm-none-eabi-gcc", "--version")
    run("pio", "run", "-e", env, "-t", "clean", timeout=180)
    require(not (output / "firmware.bin").exists(), "STALE", 4)
    run("pio", "run", "-e", env, "-v", timeout=600)
    for path in (output/"firmware.bin", output/"firmware.elf", ROOT/"platformio.ini",
                 ROOT/"include/metadata.h", ROOT/"linker/at32f405xc.ld"):
        shutil.copyfile(path, folder/path.name)
    checks = {
        "python_tests": run(sys.executable, "-m", "unittest", "discover", "-s", "scripts",
                            "-p", "test*.py", timeout=300, check=False)[0],
        "native_tests": run("pio", "test", timeout=600, check=False)[0],
    }
    for script, flag, path in (("check_memory_budget", "--elf", folder/"firmware.elf"),
                               ("summarize_stack_usage", "--build-dir", output)):
        checks[script] = run(sys.executable, f"scripts/{script}.py", "--keyboard", KB,
                             flag, path, check=False)[0]
    info = inspect(folder, variant, run)
    require(before == source(run), "SOURCE_CHANGED")
    hashes = {p.name: digest(p.read_bytes()) for p in folder.iterdir()}
    save(folder/"manifest.json", dict(variant=variant, source=before, checks=checks,
                                      files=hashes, **info))
    return info, checks
