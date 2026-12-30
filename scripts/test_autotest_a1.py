import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import zlib

from scripts.autotest import build, dfu, device
from scripts.autotest.common import Stop

ROW = ('Found DFU: [2e3c:df11] ver=0200, devnum=9, cfg=1, path="1-4", '
       'intf=0, alt=0, name="@Internal Flash  /0x08000000/128*002Kg", serial="AT32"')
WARNING = 'Upload done.\nSubmitting leave request...\ndfu-util: Error during download get_status\n'


GUID = "{12345678-ABCD-0000-0000-ABCDEF012345}"


def descriptor(guid=GUID):
    return (struct.pack("<4H", 132, 4, 7, 42) + "DeviceInterfaceGUIDs\0".encode("utf-16le")
            + struct.pack("<H", 80) + (guid+"\0\0").encode("utf-16le"))


def firmware(size=131172, fill=b'x', guid=GUID):
    prefix = (struct.pack("<II", 0x200197fc, build.BASE+9) + descriptor(guid)).ljust(size, fill)
    raw = prefix + bytes.fromhex("ffff11df3c2e000155464410")
    return raw + struct.pack("<I", ~zlib.crc32(raw) & 0xffffffff)


class A1(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.data = firmware()
        self.old = firmware(fill=b'o')
        self.calls = []
        self.count = 0
        self.mode = device.NORMAL
        self.case = ""
        self.enterContext(patch.object(device, "check", side_effect=lambda m: self.assertEqual(m,self.mode) or (1, 9)))
        self.enterContext(patch.object(device, "wait", side_effect=self.wait_mode))
        self.enterContext(patch.object(dfu.time, "sleep"))
        self.enterContext(patch.object(dfu.time, "monotonic", side_effect=iter(range(0, 30000, 30))))

    def wait_mode(self, mode, run):
        self.mode = mode

    def consume(self):
        self.count += 1

    def fake(self, *args, **kwargs):
        self.calls.append(args)
        if args[0] != "dfu-util":
            if "--fault-json" in args:
                args[-1].write_text('{"state":"VALID"}')
            if "--mux-dma" in args:
                return 0, "fallback_count : 1"
            if "--phase-json" in args:
                post = {"diag1_post_a2": {"enabled": False}}
                args[-1].write_text(json.dumps({"diag1": {"info":{"version":6}, "record":post}}))
            return 0, ""
        self.assertEqual(args[1:7], ("-d","2e3c:df11","-p","1-4","-a","0"))
        if args[-1] == "-l":
            return 0, ROW.replace("alt=0","alt=1") if self.case=="alt" else ROW
        address, flag, path = args[-3:]
        if flag == "-D":
            self.assertEqual(self.count, 1)
            self.assertEqual(path.read_bytes(), self.data)
            self.assertEqual(address, "0x08000000")
            return (74 if self.case=="write" else 0), WARNING
        self.assertEqual(flag, "-U")
        raw = self.data[:-16]
        if path.name == "backup.raw":
            self.assertEqual(address, "0x08000000:188416")
            raw = self.old[:-16].ljust(build.LIMIT,b'\xff')
            if self.case == "swap":
                (self.root/"full.bin").write_bytes(self.old)
            if self.case == "short":
                raw = raw[:-1]
            if self.case == "backup":
                return 1, ""
            if self.case == "unknown":
                raw = bytes(len(raw))
        else:
            self.assertEqual(address, "0x08000000:131172" + (":leave" if path.name=="leave.raw" else ""))
            if self.case == "verify":
                raw = bytes(len(raw))
        path.write_bytes(raw)
        if path.name=="leave.raw" and self.case in ("74","other"):
            return 74, WARNING if self.case=="74" else WARNING+"Error\n"
        return 0, ""

    def deliver(self):
        return dfu.deliver(self.root, self.fake, self.data, self.old, "off", self.consume)

    def tearDown(self):
        self.assertLessEqual(sum("--bootloader" in a for a in self.calls), 1)
        self.assertLessEqual(sum("-D" in a for a in self.calls), 1)
        for call in self.calls:
            self.assertFalse(set(call) & {"sudo","force","unprotect","erase","-R"})

    def test_success(self):
        self.assertEqual(self.deliver(), dict(written=True, delivery="PASS"))
        self.assertEqual([a[3] for a in self.calls if "-c" in a and len(a)>3],
                         ["--bootloader","--mux-fault","--mux-dma","--mux-fault","--mux-phase"])

    def test_identical(self):
        self.old = self.data
        self.assertFalse(self.deliver()["written"])
        self.assertEqual(self.count, 0)

    def test_warning(self):
        self.case = "74"
        self.assertEqual(self.deliver()["delivery"], "PASS_WITH_WARNING")
        self.assertFalse(dfu.known_leave("Error\n"+WARNING, 131172))

    def test_fail_closed(self):
        for case in ("alt","backup","short","unknown","swap","write","verify","other"):
            with self.subTest(case=case):
                self.case = case
                self.root = self.root.parent/case if self.calls else self.root/case
                self.root.mkdir()
                self.calls.clear()
                self.mode = device.NORMAL
                self.count = 0
                with self.assertRaises(Stop):
                    self.deliver()
                self.assertEqual(sum("-D" in a for a in self.calls), int(case in ("write","verify","other")))
                self.assertEqual(any(":leave" in str(a) for a in self.calls), case=="other")
                self.assertFalse(any("--mux-fault" in a for a in self.calls))

    def test_suffix(self):
        self.assertEqual(len(build.body(firmware(build.LIMIT))), build.LIMIT)
        for bad in (firmware(build.LIMIT+1), self.data[:-16], self.data[:-1]+b'!', b''):
            with self.assertRaises(Stop):
                build.body(bad)


class Devices(unittest.TestCase):
    def test_sysfs(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp)
            usb = base/"usb"
            dev = usb/"1-4"
            iface = dev/"1-4:1.3"
            iface.mkdir(parents=True)
            (usb/iface.name).symlink_to(iface)
            (dev/"idVendor").write_text("0108")
            (dev/"idProduct").write_text("0111")
            (dev/"speed").write_text("480")
            node = base/"hidraw22"
            node.mkdir()
            (iface/"hid").mkdir()
            (node/"device").symlink_to(iface/"hid")
            entry = dict(path=b"/dev/hidraw22",vendor_id=264,product_id=273,
                         interface_number=3,usage_page=0xffab,usage=171)
            with patch.object(device,"USB",usb), patch.object(device,"HID",base), patch.object(device.os,"access",return_value=True):
                self.assertEqual(device.select([entry]),entry)
                for entries in ([entry,entry], [dict(entry,usage=0)]):
                    with self.assertRaises(Stop):
                        device.select(entries)
                (usb/"1-5").symlink_to(dev)
                with self.assertRaises(Stop):
                    device.check(device.NORMAL)
                (usb/"1-5").unlink()
                dev.rename(usb/"1-6")
                with self.assertRaises(Stop):
                    device.check(device.NORMAL)

    def test_timeout(self):
        with patch.object(device,"inventory",return_value={device.NORMAL:[],device.DFU:[]}), \
             patch.object(device.time,"monotonic",side_effect=[0,1,16]), patch.object(device.time,"sleep"):
            with self.assertRaisesRegex(Stop,"USB_TIMEOUT"):
                device.wait(device.NORMAL,None)
