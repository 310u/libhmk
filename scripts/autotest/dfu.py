from dataclasses import dataclass
from typing import NamedTuple
import fcntl
import json
import os
import re
import sys
import time
from pathlib import Path

from . import device, measure
from .build import LIMIT, body
from .common import Stop, require, save, digest

ADDRESS = "0x08000000"


_FIELD = re.compile(r'([a-z]+)=("[^"]*"|[0-9a-fA-F]+)(,\s*|$)')


class Identity(NamedTuple):
    bus: int
    port: str
    vid_pid: str
    devnum: int
    cfg: str
    intf: str
    ver: str
    serial: str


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
    return Identity(int(device.PORT.split("-")[0]), device.PORT, device.DFU,
                    int(identity["devnum"]), identity["cfg"], identity["intf"],
                    identity["ver"], identity["serial"].strip('"'))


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


def known_leave(text, size, observed=None):
    lines = [s.strip() for s in text.splitlines() if s.strip()]
    valid = lines[-3:] == ["Upload done.", "Submitting leave request...",
                           "dfu-util: Error during download get_status"]
    last = None
    for line in lines[:-3] if valid else lines:
        if line in _LEAVE_PREFIX or re.fullmatch(r'DfuSe interface name: "Internal Flash *"', line):
            continue
        match = re.fullmatch(r"Upload\s+\[[-= >]*\]\s+([0-9]{1,3})%\s+([0-9]{1,12}) bytes", line)
        if not match:
            valid = False
            continue
        percent, amount = map(int, match.groups())
        if (percent > 100 or amount > size or
                (last and (percent < last[0] or amount < last[1] or
                           (last[0] == 100 and last[1] != amount)))):
            valid = False
        last = percent, amount
    if observed is not None:
        observed["progress"] = dict(percent=last[0], bytes=last[1]) if last else None
    return valid and (last is None or last == (100, size))


@dataclass
class Session:
    folder: Path
    size: int
    initial: Identity | None = None
    no_write: bool = False
    reads: int = 0

    def confirm(self, run, base, stage):
        audit = dict(stage=stage, initial=self.initial, current=None)
        try:
            before = audit["before"] = device.check(device.DFU)
            current = audit["current"] = layout(run(*base, "-l")[1])
            after = audit["after"] = device.check(device.DFU)
            require(before == after == (current.bus, current.devnum)
                    and self.initial in (None, current), "DFU_SESSION_CHANGED")
            self.initial = current
            audit["initial"] = current
        except (Stop, OSError, ValueError) as exc:
            audit["failure"] = str(exc)
            if isinstance(exc, Stop) and exc.code == 8:
                raise
            if self.initial is not None or not isinstance(exc, Stop):
                raise Stop("DFU_SESSION_CHANGED") from exc
            raise
        finally:
            for key in ("initial", "current"):
                if audit[key] is not None:
                    audit[key] = audit[key]._asdict()
            save(self.folder / (stage+".target.json"), audit)


def transfer(run, address, flag, file, leave=False, pinned=None, *, session, count_write=None):
    base = ["dfu-util", "-d", device.DFU, "-p", device.PORT, "-a", "0"]
    stage = "write" if flag == "-D" else Path(file).stem
    if session.no_write:
        allowed = [(f"{ADDRESS}:{LIMIT}", False), (f"{ADDRESS}:{session.size}", False),
                   (f"{ADDRESS}:{session.size}:leave", True)]
        require(flag == "-U" and session.reads < len(allowed)
                and (address, leave) == allowed[session.reads], "READ_ONLY")
        session.reads += 1
    session.confirm(run, base, stage)
    if flag == "-D":
        require(file.read_bytes() == pinned, "INPUT_CHANGED")
        count_write()
    rc, log = run(*base, "-s", address, flag, file, timeout=120, check=False)
    from .execution import notify
    notify("CHECK")
    if rc == 74 and leave and flag == "-U" and address == f"{ADDRESS}:{session.size}:leave":
        observed = dict(rc=rc, requested=session.size, progress=None)
        valid = known_leave(log, session.size, observed)
        save(session.folder/"leave.progress.json", observed)
        require(valid, "TRANSFER", 5)
    else:
        require(rc == 0, "TRANSFER", 5)
    return rc


def deliver(folder, run, data, recovery, variant, count_write, *, no_write=False, context=None):
    from .execution import notify
    app, current = body(data), body(recovery)
    for name, blob in (("full.bin", data), ("recovery.bin", recovery)):
        with (folder/name).open("xb") as f:
            f.write(blob)
            f.flush()
            os.fsync(f.fileno())
        run("dfu-suffix", "-c", folder/name)
    device.check(device.NORMAL)
    measure.probe(run, "--bootloader")
    device.wait(device.DFU, run)

    session = Session(folder, len(app), no_write=no_write)

    def upload(name, size, leave=False):
        path = folder/name
        require(not os.path.lexists(path), "EXISTS")
        address = f"{ADDRESS}:{size}" + (":leave" if leave else "")
        rc = transfer(run, address, "-U", path, leave, session=session)
        blob = path.read_bytes()
        save(folder/(name+".json"), dict(size=len(blob), sha256=digest(blob), rc=rc))
        require(len(blob) == size, "SHORT_UPLOAD", 5)
        return blob, rc

    backup, _ = upload("backup.raw", LIMIT)
    if no_write:
        require(backup.startswith(app), "READ_ONLY_MISMATCH")
    require(backup.startswith(current), "UNKNOWN_FIRMWARE")
    write = not backup.startswith(app)
    notify("BACKED_UP", skip_reason=None if write else "IDENTICAL")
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
            transfer(run, ADDRESS, "-D", Path(f"/proc/{os.getpid()}/fd/{fd}"), pinned=data,
                     session=session, count_write=count_write)
        finally:
            os.close(fd)
    for leave in (False, True):
        blob, rc = upload("leave.raw" if leave else "verify.raw", len(app), leave)
        require(blob == app and digest(blob) == digest(app), "READBACK", 5)
        notify("LEFT" if leave else "VERIFIED")
    device.wait(device.NORMAL, run)
    notify("RETURNED")
    measure.acquire(folder, run, variant, "dfu_leave", context)
    return dict(written=write, delivery="PASS_WITH_WARNING" if rc else "PASS")
