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


_FIELD = re.compile(r'([a-z]+)=("[^"]*"|[0-9a-fA-F]+)(,\s*|$)')


def layout(text):
    identity = None
    seen = set()
    for line in text.splitlines():
        if "Found DFU:" not in line:
            continue
        header = re.match(r'Found DFU: \[2e3c:df11\]\s+', line)
        require(header, "FLASH_LAYOUT")
        pos = header.end()
        fields = {}
        while pos < len(line):
            match = _FIELD.match(line, pos)
            require(match and match[1] not in fields, "FLASH_LAYOUT")
            fields[match[1]] = match[2]
            pos = match.end()
            require(not match[3] or pos < len(line), "FLASH_LAYOUT")

        require(fields.keys() == {"ver", "devnum", "cfg", "intf", "path", "alt", "name", "serial"}
                and fields["path"] == f'"{device.PORT}"' and fields["intf"] == "0"
                and re.fullmatch(r"[0-9a-fA-F]{4}", fields["ver"])
                and fields["devnum"].isdecimal() and fields["cfg"].isdecimal()
                and fields["serial"].startswith('"') and fields["name"].startswith('"'),
                "FLASH_LAYOUT")
        alt = fields.pop("alt")
        name = fields.pop("name")
        require(alt in ("0", "1") and alt not in seen and
                (identity is None or identity == fields), "FLASH_LAYOUT")
        identity = fields
        seen.add(alt)
        if alt == "0":
            require(re.fullmatch(r'"@Internal Flash\s*/0x08000000/128\*0*2Kg"', name),
                    "FLASH_LAYOUT")
    require("0" in seen, "FLASH_LAYOUT")


# Only accept known 0.11 output before the terminal sequence. In particular
# "No error" is safe only as part of the complete idle status line.
_LEAVE_PREFIX = {
    "dfu-util 0.11",
    "Copyright 2005-2009 Weston Schmidt, Harald Welte and OpenMoko Inc.",
    "Copyright 2010-2021 Tormod Volden and Stefan Schmidt",
    "This program is Free Software and has ABSOLUTELY NO WARRANTY",
    "Please report bugs to http://sourceforge.net/p/dfu-util/tickets/",
    "Opening DFU capable USB device...",
    "Device ID 2e3c:df11",
    "Device DFU version 011a",
    "Claiming USB DFU Interface...",
    "Setting Alternate Interface #0 ...",
    "Determining device status...",
    "DFU state(2) = dfuIDLE, status(0) = No error condition is present",
    "DFU mode device DFU version 011a",
    "Device returned transfer size 2048",
}


def known_leave(text):
    lines = [s.strip() for s in text.splitlines() if s.strip()]
    if lines[-3:] != ["Upload done.", "Submitting leave request...",
                      "dfu-util: Error during download get_status"]:
        return False
    return all(line in _LEAVE_PREFIX or
               re.fullmatch(r'DfuSe interface name: "Internal Flash *"', line) or
               re.fullmatch(r"Upload\s+\[[-= >]*\]\s+(?:100|\d{1,2})%\s+\d+ bytes", line)
               for line in lines[:-3])


def transfer(run, address, flag, file, leave=False, pinned=None):
    device.check(device.DFU)
    base = ["dfu-util", "-d", device.DFU, "-p", device.PORT, "-a", "0"]
    layout(run(*base, "-l")[1])
    device.check(device.DFU)
    if flag == "-D":
        require(file.read_bytes() == pinned, "INPUT_CHANGED")
    rc, log = run(*base, "-s", address, flag, file, timeout=120, check=False)
    leave_read = leave and flag == "-U" and re.fullmatch(ADDRESS + r":[1-9][0-9]*:leave", address)
    require(rc == 0 or (leave_read and rc == 74 and known_leave(log)), "TRANSFER", 5)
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
