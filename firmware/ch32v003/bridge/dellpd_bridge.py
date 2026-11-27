"""PC side of the Dell-PD bridge (CH32V003, USB HID 1209:d003, feature report 0xAA).

Windows only, uses hid.dll/setupapi.dll via ctypes (no extra packages).

  python dellpd_bridge.py info
  python dellpd_bridge.py bootloader                          reboot into the USB bootloader for flashing
  python dellpd_bridge.py scan
  python dellpd_bridge.py i2c-read  <addr> <reg> [n]          e.g. i2c-read 0x22 0x09
  python dellpd_bridge.py i2c-write <addr> <reg> <byte>...    e.g. i2c-write 0x22 0x0a 4
  python dellpd_bridge.py ch224q                              status, current, source PDOs
  python dellpd_bridge.py ch224q-set <5|9|12|15|20|28>        request a fixed voltage
  python dellpd_bridge.py id-get
  python dellpd_bridge.py id-set --preset 45|65|90            genuine/synthetic images as in the ESP32 firmware
  python dellpd_bridge.py id-set --string DELL00AC... [--ds2501|--ds2502] [--crc16|--no-crc16]
  python dellpd_bridge.py ow-log [--clear]
  python dellpd_bridge.py ow-param [--hold us] [--one-max us]
  python dellpd_bridge.py ow-slots                            timing of the first slots of the last session
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time

VID_PID = "vid_1209&pid_d003"
REPORT_ID = 0xAA
REPORT_LEN = 255

OP_INFO, OP_I2C_SCAN, OP_I2C_READ, OP_I2C_WRITE = 0x01, 0x10, 0x11, 0x12
OP_ID_GET, OP_ID_SET, OP_OW_LOG, OP_OW_CLEAR, OP_OW_SLOTS, OP_OW_PARAM = 0x20, 0x21, 0x22, 0x23, 0x24, 0x25
OP_BOOTLOADER = 0x30
STATUS_TEXT = {0: "ok", 1: "unknown command", 2: "bad argument", 3: "NACK", 4: "I2C timeout",
               5: "I2C bus busy", 6: "flash write failed"}
END_TEXT = ["ok", "timeout (master stopped)", "new reset during command", "Match ROM: other ID",
            "Search ROM: other branch", "ROM command only", "unknown ROM command", "unknown memory command",
            "write command ignored"]

CH224Q_ADDR = 0x22
CH224Q_VOLT_CODE = {5: 0, 9: 1, 12: 2, 15: 3, 20: 4, 28: 5}

# ID presets, identical to images::w45/w65/w90 of the ESP32 firmware
PRESETS = {
    90: dict(type=1, crc16=True, rom=bytes([0x09, 0x57, 0xE7, 0x55, 0x1B, 0x00, 0x00, 0x3E]),
             status=bytes([0xFF] * 7 + [0x00]), string="DELL00AC090195046CN0Y4M8K7243847728B5A02"),
    65: dict(type=0, crc16=False, rom=bytes([0x11, 0xB1, 0xF2, 0x7F, 0x09, 0x00, 0x00, 0x6F]),
             status=bytes([0x4D, 0x7F, 0x7F, 0xE8, 0x03, 0x24, 0xFF, 0xDF]),
             string="DELL00AC065195033CN01XRN14866126E5OOGA01"),
    45: dict(type=1, crc16=True, rom=bytes([0x09, 0x52, 0x8D, 0xED, 0x65, 0x00, 0x00, 0xEF]),
             status=bytes([0xFF] * 7 + [0x00]), string="DELL00AC045195023CN0CDF577243865Q27F2A05"),
}

# ------------------------------------------------------------------------------------------------ Windows HID

hid = ctypes.WinDLL("hid")
setupapi = ctypes.WinDLL("setupapi")
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)


class GUID(ctypes.Structure):
    _fields_ = [("Data1", wt.DWORD), ("Data2", wt.WORD), ("Data3", wt.WORD), ("Data4", ctypes.c_ubyte * 8)]


class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("InterfaceClassGuid", GUID), ("Flags", wt.DWORD),
                ("Reserved", ctypes.c_void_p)]


setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(GUID), wt.LPCWSTR, wt.HWND, wt.DWORD]
setupapi.SetupDiEnumDeviceInterfaces.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(GUID), wt.DWORD,
                                                 ctypes.POINTER(SP_DEVICE_INTERFACE_DATA)]
setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [ctypes.c_void_p, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA),
                                                      ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD),
                                                      ctypes.c_void_p]
setupapi.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]
kernel32.CreateFileW.restype = ctypes.c_void_p
kernel32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, ctypes.c_void_p, wt.DWORD, wt.DWORD, ctypes.c_void_p]
kernel32.CloseHandle.argtypes = [ctypes.c_void_p]
hid.HidD_GetFeature.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wt.ULONG]
hid.HidD_SetFeature.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wt.ULONG]


def find_device_path():
    guid = GUID()
    hid.HidD_GetHidGuid(ctypes.byref(guid))
    devs = setupapi.SetupDiGetClassDevsW(ctypes.byref(guid), None, None, 0x12)  # PRESENT | DEVICEINTERFACE
    try:
        i = 0
        while True:
            ifd = SP_DEVICE_INTERFACE_DATA()
            ifd.cbSize = ctypes.sizeof(ifd)
            if not setupapi.SetupDiEnumDeviceInterfaces(devs, None, ctypes.byref(guid), i, ctypes.byref(ifd)):
                return None
            i += 1
            need = wt.DWORD()
            setupapi.SetupDiGetDeviceInterfaceDetailW(devs, ctypes.byref(ifd), None, 0, ctypes.byref(need), None)
            buf = ctypes.create_string_buffer(need.value)
            ctypes.c_uint32.from_buffer(buf).value = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
            if setupapi.SetupDiGetDeviceInterfaceDetailW(devs, ctypes.byref(ifd), buf, need, None, None):
                path = ctypes.wstring_at(ctypes.addressof(buf) + 4)
                if VID_PID in path.lower():
                    return path
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(devs)


class Bridge:
    def __init__(self):
        path = find_device_path()
        if not path:
            sys.exit("Bridge 1209:d003 not found (app not running? the bootloader shows up as 1209:b003)")
        self.h = kernel32.CreateFileW(path, 0xC0000000, 0x03, None, 3, 0, None)
        if self.h in (None, ctypes.c_void_p(-1).value):
            sys.exit(f"CreateFile failed ({ctypes.get_last_error()})")
        self.seq = int(time.time()) & 0xFF

    def close(self):
        kernel32.CloseHandle(self.h)

    def command(self, op, args=b"", timeout=3.0):
        self.seq = (self.seq + 1) & 0xFF or 1
        out = bytes([REPORT_ID, self.seq, op]) + bytes(args)
        buf = (ctypes.c_ubyte * REPORT_LEN)(*out.ljust(REPORT_LEN, b"\0"))
        t0 = time.time()
        while not hid.HidD_SetFeature(self.h, buf, REPORT_LEN):   # busy (e.g. 1-Wire session) -> retry
            if time.time() - t0 > timeout:
                raise OSError(f"HidD_SetFeature failed ({ctypes.get_last_error()})")
            time.sleep(0.02)
        while time.time() - t0 < timeout:
            rb = (ctypes.c_ubyte * REPORT_LEN)()
            rb[0] = REPORT_ID
            if hid.HidD_GetFeature(self.h, rb, REPORT_LEN):
                r = bytes(rb)
                if r[1] == self.seq and r[2] == op:
                    status, n = r[3], r[4]
                    return status, r[5:5 + n]
            time.sleep(0.01)
        raise TimeoutError("no response from the bridge")

    def check(self, op, args=b""):
        status, data = self.command(op, args)
        if status:
            raise RuntimeError(STATUS_TEXT.get(status, f"error {status}"))
        return data

    def i2c_read(self, addr, reg, n=1):
        return self.check(OP_I2C_READ, bytes([addr, reg, n]))

    def i2c_write(self, addr, reg, data):
        self.check(OP_I2C_WRITE, bytes([addr, reg, len(data)]) + bytes(data))


# ------------------------------------------------------------------------------------------------ ID record

def unpack_id(d):
    magic, typ, flags = struct.unpack_from("<HBB", d, 0)
    return dict(type=typ, crc16=bool(flags & 1), rom=d[4:12], status=d[12:20],
                string=d[20:60].decode("ascii", "replace"))


def pack_id(rec):
    s = rec["string"].encode("ascii")
    if len(s) != 40:
        raise ValueError(f"ID string must have 40 characters, has {len(s)}")
    body = struct.pack("<HBB", 0xD311, rec["type"], 1 if rec["crc16"] else 0) + rec["rom"] + rec["status"] + s
    return body + bytes(4)  # reserved + checksum (filled in by the firmware)


def crc8_maxim(data):
    crc = 0
    for b in data:
        for _ in range(8):
            mix = (crc ^ b) & 1
            crc >>= 1
            if mix:
                crc ^= 0x8C
            b >>= 1
    return crc


def print_id(rec):
    s = rec["string"]
    rom = rec["rom"]
    chip = "DS2502 (128 B)" if rec["type"] else "DS2501 (64 B)"
    print(f"chip     {chip}, CRC16 {'yes' if rec['crc16'] else 'no'}")
    print(f"ROM      {rom.hex(' ')}  (CRC {'ok' if crc8_maxim(rom[:7]) == rom[7] else 'WRONG'})")
    print(f"status   {rec['status'].hex(' ')}")
    print(f"string   {s}")
    if s.startswith("DELL00AC"):
        print(f"         {int(s[8:11])} W, {int(s[11:14]) / 10:.1f} V, {int(s[14:17]) / 10:.1f} A, serial {s[17:]}")


# ------------------------------------------------------------------------------------------------ commands

def num(s):
    return int(s, 0)


def cmd_ch224q(b):
    st = b.i2c_read(CH224Q_ADDR, 0x09)[0]
    names = [n for bit, n in [(0, "BC"), (1, "QC2"), (2, "QC3"), (3, "PD"), (4, "EPR")] if st & (1 << bit)]
    print(f"status 0x{st:02x}: {' '.join(names) or 'no protocol'}")
    print(f"current limit: {b.i2c_read(CH224Q_ADDR, 0x50)[0] * 50} mA")
    hdr = b.i2c_read(CH224Q_ADDR, 0x60) [0] | (b.i2c_read(CH224Q_ADDR, 0x61)[0] << 8)
    if hdr & 0x8000:
        print(f"source caps header 0x{hdr:04x}: EPR (not decoded)")
        return
    n = (hdr >> 12) & 7
    print(f"source PDOs: {n}")
    for i in range(n):
        raw = bytes(b.i2c_read(CH224Q_ADDR, 0x62 + 4 * i + k)[0] for k in range(4))
        pdo = int.from_bytes(raw, "little")
        typ = pdo >> 30
        if typ == 0:
            print(f"  {i + 1}: fixed {((pdo >> 10) & 0x3FF) * 50} mV, {(pdo & 0x3FF) * 10} mA")
        elif typ == 3 and ((pdo >> 28) & 3) == 0:
            print(f"  {i + 1}: PPS {((pdo >> 8) & 0xFF) * 100}-{((pdo >> 17) & 0xFF) * 100} mV, {(pdo & 0x7F) * 50} mA")
        else:
            print(f"  {i + 1}: type {typ}, raw 0x{pdo:08x}")


def main():
    sys.stdout.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(description="Dell-PD bridge (CH32V003)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("bootloader", help="reboot into the USB bootloader (1209:b003) for flashing")
    sub.add_parser("scan")
    p = sub.add_parser("i2c-read"); p.add_argument("addr", type=num); p.add_argument("reg", type=num)
    p.add_argument("n", type=num, nargs="?", default=1)
    p = sub.add_parser("i2c-write"); p.add_argument("addr", type=num); p.add_argument("reg", type=num)
    p.add_argument("data", type=num, nargs="+")
    sub.add_parser("ch224q")
    p = sub.add_parser("ch224q-set"); p.add_argument("volt", type=int, choices=sorted(CH224Q_VOLT_CODE))
    sub.add_parser("id-get")
    p = sub.add_parser("id-set")
    p.add_argument("--preset", type=int, choices=sorted(PRESETS))
    p.add_argument("--string")
    g = p.add_mutually_exclusive_group(); g.add_argument("--ds2501", action="store_true")
    g.add_argument("--ds2502", action="store_true")
    g = p.add_mutually_exclusive_group(); g.add_argument("--crc16", action="store_true")
    g.add_argument("--no-crc16", action="store_true")
    p = sub.add_parser("ow-log"); p.add_argument("--clear", action="store_true")
    sub.add_parser("ow-slots")
    p = sub.add_parser("ow-param"); p.add_argument("--hold", type=int, default=0, help="low time for a 0 bit [us]")
    p.add_argument("--one-max", type=int, default=0, help="master slot low shorter than this = 1 [us]")
    a = ap.parse_args()

    b = Bridge()
    try:
        if a.cmd == "bootloader":
            b.check(OP_BOOTLOADER)
            print("rebooting into the bootloader (1209:b003)")
        elif a.cmd == "info":
            print(b.check(OP_INFO).decode("ascii", "replace"))
        elif a.cmd == "scan":
            found = b.check(OP_I2C_SCAN)
            print("I2C devices:", " ".join(f"0x{x:02x}" for x in found) or "none")
        elif a.cmd == "i2c-read":
            print(b.i2c_read(a.addr, a.reg, a.n).hex(" "))
        elif a.cmd == "i2c-write":
            b.i2c_write(a.addr, a.reg, a.data)
            print("ok")
        elif a.cmd == "ch224q":
            cmd_ch224q(b)
        elif a.cmd == "ch224q-set":
            b.i2c_write(CH224Q_ADDR, 0x0A, [CH224Q_VOLT_CODE[a.volt]])
            time.sleep(0.5)
            print(f"requested {a.volt} V")
            cmd_ch224q(b)
        elif a.cmd == "id-get":
            print_id(unpack_id(b.check(OP_ID_GET)))
        elif a.cmd == "id-set":
            if a.preset:
                rec = dict(PRESETS[a.preset])
            else:
                rec = unpack_id(b.check(OP_ID_GET))      # keep ROM/status/type, change what is given
            if a.string:
                rec["string"] = a.string
            if a.ds2501: rec["type"] = 0
            if a.ds2502: rec["type"] = 1
            if a.crc16: rec["crc16"] = True
            if a.no_crc16: rec["crc16"] = False
            print_id(unpack_id(b.check(OP_ID_SET, pack_id(rec))))
            print("stored in flash")
        elif a.cmd == "ow-param":
            d = b.check(OP_OW_PARAM, bytes([a.hold, a.one_max]))
            print(f"hold for 0: {d[0]} us, write slot = 1 if low < {d[1]} us")
        elif a.cmd == "ow-slots":
            d = b.check(OP_OW_SLOTS)
            n = d[0]
            print(f"first {n} slots of the last session (period = fall to fall):")
            bits = ""
            for i in range(n):
                period, low = struct.unpack_from("<HH", d, 1 + 4 * i)
                bit = "1" if low < 15 else "0"
                bits += bit
                print(f"  {i:2d}: period {period:4d} us  low {low:4d} us  -> {bit}")
            print("bits (LSB first):", " ".join(bits[i:i + 8] for i in range(0, len(bits), 8)))
        elif a.cmd == "ow-log":
            d = b.check(OP_OW_LOG)
            total, n = struct.unpack_from("<IB", d, 0)
            print(f"1-Wire sessions total: {total}, last {n}:")
            for i in range(n):
                reset_us, rom, mem, addr, sent, end = struct.unpack_from("<HBBHBB", d, 5 + 8 * i)
                txt = END_TEXT[end] if end < len(END_TEXT) else str(end)
                print(f"  reset {reset_us:4d} us  ROM 0x{rom:02x}  mem 0x{mem:02x}  addr 0x{addr:04x}  "
                      f"sent {sent:3d}  {txt}")
            if a.clear:
                b.check(OP_OW_CLEAR)
                print("log cleared")
    finally:
        b.close()


if __name__ == "__main__":
    main()
