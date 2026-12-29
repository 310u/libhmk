import fcntl
import json
import os
import re
import sys
import time
from pathlib import Path

from . import device
from .build import LIMIT, body
from .common import require, save, digest

ADDRESS = "0x08000000"


def layout(text):
    rows = [line for line in text.splitlines() if "Found DFU:" in line and "alt=0," in line]
    require(len(rows) == 1 and re.fullmatch(
        r'Found DFU: \[2e3c:df11\].*path="1-4",\s*intf=0,\s*alt=0,\s*'
        r'name="@Internal Flash\s*/0x08000000/128\*0*2Kg",\s*serial="[^"]*"',
        rows[0]), "FLASH_LAYOUT")


def known_leave(text):
    lines = [s.strip().removeprefix("dfu-util: ") for s in text.splitlines()]
    markers = ["Upload done.", "Submitting leave request...", "Error during download get_status"]
    return [s for s in lines if s in markers or re.search(
        r"error|failed|cannot|timeout|warning|unable|invalid", s, re.I)] == markers and lines[-1] == markers[-1]


def transfer(run, address, flag, file, leave=False, pinned=None):
    device.check(device.DFU)
    base = ["dfu-util", "-d", device.DFU, "-p", device.PORT, "-a", "0"]
    layout(run(*base, "-l")[1])
    device.check(device.DFU)
    if flag == "-D":
        require(file.read_bytes() == pinned, "INPUT_CHANGED")
    rc, log = run(*base, "-s", address, flag, file, timeout=120, check=False)
    require(rc == 0 or (leave and rc == 74 and known_leave(log)), "TRANSFER", 5)
    return rc


def probe(run, *args):
    run(sys.executable, "-c",
        "from scripts.autotest.device import diagnostic; import sys; diagnostic('send', *sys.argv[1:])",
        *args)


def deliver(folder, run, data, recovery, variant, count_write):
    app, current = body(data), body(recovery)
    for name, blob in (("full.bin", data), ("recovery.bin", recovery)):
        with (folder/name).open("xb") as f:
            f.write(blob)
            f.flush()
            os.fsync(f.fileno())
        run("dfu-suffix", "-c", folder/name)
    device.check(device.NORMAL)
    probe(run, "--bootloader")
    device.wait(device.DFU, run)

    def upload(name, size, leave=False):
        path = folder/name
        require(not os.path.lexists(path), "EXISTS")
        address = f"{ADDRESS}:{size}" + (":leave" if leave else "")
        rc = transfer(run, address, "-U", path, leave)
        blob = path.read_bytes()
        save(folder/(name+".json"), dict(size=len(blob), sha256=digest(blob), rc=rc))
        require(len(blob) == size, "SHORT_UPLOAD", 5)
        return blob, rc

    backup, _ = upload("backup.raw", LIMIT)
    require(backup.startswith(current), "UNKNOWN_FIRMWARE")
    write = not backup.startswith(app)
    if write:
        path = folder/"full.bin"
        require(path.read_bytes() == data and (folder/"recovery.bin").read_bytes() == recovery,
                "INPUT_CHANGED")
        # dfu-util reopens its input by name. Expose only immutable bytes.
        fd = os.memfd_create("firmware.bin", os.MFD_ALLOW_SEALING)
        try:
            require(os.write(fd, data) == len(data), "PIN_FAILED")
            fcntl.fcntl(fd, fcntl.F_ADD_SEALS, fcntl.F_SEAL_WRITE | fcntl.F_SEAL_GROW |
                        fcntl.F_SEAL_SHRINK | fcntl.F_SEAL_SEAL)
            count_write()
            transfer(run, ADDRESS, "-D", Path(f"/proc/{os.getpid()}/fd/{fd}"), pinned=data)
        finally:
            os.close(fd)
    for leave in (False, True):
        blob, rc = upload("leave.raw" if leave else "verify.raw", len(app), leave)
        require(blob == app and digest(blob) == digest(app), "READBACK", 5)
    device.wait(device.NORMAL, run)
    time.sleep(30)
    phase = folder/"phase.json"
    probe(run, "--mux-fault", "--fault-json", folder/"before.json")
    probe(run, "--mux-dma")
    probe(run, "--mux-fault", "--fault-json", folder/"after.json")
    probe(run, "--mux-phase", "--phase-json", phase)
    diag = json.loads(phase.read_text())["diag1"]
    require(diag["info"]["version"] == 6 and
            diag["record"]["diag1_post_a2"]["enabled"] is (variant == "on"), "VERSION", 5)
    return dict(written=write, delivery="PASS_WITH_WARNING" if rc else "PASS")
