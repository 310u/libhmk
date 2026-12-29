import os
from pathlib import Path
import sys
import time

from .common import Stop, require

USB = Path("/sys/bus/usb/devices")
HID = Path("/sys/class/hidraw")
PORT = "1-4"
NORMAL = "0108:0111"
DFU = "2e3c:df11"


def inventory():
    result = {NORMAL: [], DFU: []}
    for vendor in USB.glob("*/idVendor"):
        dev = vendor.parent
        key = vendor.read_text().strip() + ":" + (dev/"idProduct").read_text().strip()
        if key in result:
            result[key].append(dev.name)
    return result


def check(mode):
    devices = inventory()
    require(devices[mode] == [PORT] and sum(map(len, devices.values())) == 1, "USB_TARGET")
    dev = USB / PORT
    if mode == NORMAL:
        require((dev/"speed").read_text().strip() == "480", "USB_SPEED")
    else:
        return int((dev/"busnum").read_text()), int((dev/"devnum").read_text())


def select(entries):
    check(NORMAL)
    candidates = []
    for d in entries:
        if (d["vendor_id"], d["product_id"], d.get("interface_number"),
            d.get("usage_page"), d.get("usage")) != (264, 273, 3, 0xffab, 0xab):
            continue
        node = Path(os.fsdecode(d["path"]))
        interface = (USB / (PORT + ":1.3")).resolve(strict=True)
        path = (HID/node.name/"device").resolve(strict=True)
        if (interface.parent == (USB/PORT).resolve(strict=True) and interface in path.parents
                and node.parent == Path("/dev") and os.access(node, os.R_OK | os.W_OK)):
            candidates.append(d)
    require(len(candidates) == 1, "HID_TARGET")
    return candidates[0]


def wait(mode, run):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        devices = inventory()
        require(all(paths in ([], [PORT]) for paths in devices.values())
                and sum(map(len, devices.values())) <= 1, "USB_CHANGED")
        if devices[mode]:
            check(mode)
            if mode == DFU:
                return
            rc, _ = run(sys.executable, "-m", "scripts.autotest.device", "list",
                        timeout=max(.01, deadline-time.monotonic()), check=False)
            if rc == 0 and time.monotonic() <= deadline:
                return
        time.sleep(.15)
    raise Stop("USB_TIMEOUT", 5)


def diagnostic(action, *args):
    # Only this child imports the Linux backend. Pin scan_rate_diag to one path.
    import hidraw
    from scripts import scan_rate_diag as diag
    selected = select(hidraw.enumerate(264, 273))
    print(os.fsdecode(selected["path"]), flush=True)
    if action == "list":
        return
    sys.modules["hid"] = hidraw
    diag.find_raw_hid_device = lambda vid, pid: selected
    sys.argv = ["scan_rate_diag.py", *args]
    diag.main()


if __name__ == "__main__":
    require(sys.argv[1:] == ["list"], "LIST_ONLY")
    diagnostic("list")
