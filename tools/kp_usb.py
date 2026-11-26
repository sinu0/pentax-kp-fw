"""Test on the real KP over USB (PTP) without taking the SD card out: put files on the card, read logs back, control
the camera. Only the stock firmware's PTP operations are used (table: PtpPackageBuilder 0x40a08058, fw 1.31), through
a whitelist: FormatStore, PentaxShutdown, InvokeCameraTask, PtpGeneralCommand and SetDevicePropValue are never sent,
and DeleteObject and writes only for files under KPHB/ or script/ (so never a firmware file or a photo).

The camera: Setup menu, USB connection = PTP, cable in, camera on.

  ./kp usb info                         device info and storage
  ./kp usb ls [DIR]                     files on the card (e.g. KPHB)
  ./kp usb get KPHB/SOUND.LOG [LOCAL]   copy a file from the card (LOCAL '-' = print)
  ./kp usb put LOCAL KPHB/APPS/X.KPHB   copy a file to the card (replaces it if it exists)
  ./kp usb logs                         print every KPHB/*.LOG
  ./kp usb do "press menu" "sleep 500" "press ok"
                                        run commands through the test agent (AGENT.KPHB, launcher cards) and print
                                        its AGENT.OUT; commands: mods/assets/kphb/agent.c (press/hold/release KEY,
                                        sleep, run/spawn PATH, peek ADDR LEN, ping)
  ./kp usb sync                         copy the built apps (menu, agent, patcher, apps) to the card where they differ
  ./kp usb remote on|off                Pentax remote (tether) mode: SetPentaxVendorMode P3=1|0, what Image Transmitter
                                        sends first; in debug mode the camera sits on "PC DEBUG" until then
  ./kp usb selftest                     encode/decode checks, no camera needed
"""
import argparse
import struct
import sys
import time
from pathlib import Path

KPHB_DIR = Path(__file__).resolve().parents[1] / "mods/assets/kphb"
SYNC = {"loader_ram.bin": "KPHB/LOADER.BIN", "menu.kphb": "KPHB/MENU.KPHB", "agent.kphb": "KPHB/AGENT.KPHB", "patcher.kphb": "KPHB/PATCHER.KPHB",
        "hello.kphb": "KPHB/APPS/HELLO.KPHB", "lvhist.kphb": "KPHB/APPS/LVHIST.KPHB",
        "doom.kphb": "KPHB/APPS/DOOM.KPHB", "usbconn.kphb": "KPHB/APPS/USBCONN.KPHB"}

CMD, DATA, RESP, EVENT = 1, 2, 3, 4
OK = 0x2001
OP = {
    "GetDeviceInfo": 0x1001, "OpenSession": 0x1002, "CloseSession": 0x1003, "GetStorageIDs": 0x1004,
    "GetStorageInfo": 0x1005, "GetObjectHandles": 0x1007, "GetObjectInfo": 0x1008, "GetObject": 0x1009,
    "DeleteObject": 0x100B, "SendObjectInfo": 0x100C, "SendObject": 0x100D, "GetDevicePropDesc": 0x1014,
    "GetDevicePropValue": 0x1015, "GetPartialObject": 0x101B,
    "SetPentaxVendorMode": 0x9001, "GetAllCondition": 0x900F,
}
ALLOWED = set(OP.values())
DELETE_OK = ("KPHB/", "SCRIPT/")
FOLDER = 0x3001


def pstr(s):
    if not s:
        return b"\0"
    u = (s + "\0").encode("utf-16-le")
    return bytes([len(s) + 1]) + u


def read_pstr(b, o):
    n = b[o]
    o += 1
    s = b[o:o + 2 * n].decode("utf-16-le").rstrip("\0")
    return s, o + 2 * n


def object_info(storage, parent, name, size, fmt=0x3000):
    """ObjectInfo dataset (PTP 1.0 5.5.2) for SendObjectInfo"""
    return (struct.pack("<IHHIHIIIIIIIHII", storage, fmt, 0, size, 0, 0, 0, 0, 0, 0, 0, parent, 0, 0, 0)
            + pstr(name) + pstr("") + pstr("") + pstr(""))


def parse_device_info(b):
    """DeviceInfo dataset (PTP 1.0 5.5.1); the serial number is left out (private)"""
    ver, vext, vver = struct.unpack_from("<HIH", b, 0)
    vdesc, o = read_pstr(b, 8)
    mode, = struct.unpack_from("<H", b, o)
    o += 2
    arrays = []
    for _ in range(5):
        n, = struct.unpack_from("<I", b, o)
        arrays.append(list(struct.unpack_from(f"<{n}H", b, o + 4)))
        o += 4 + 2 * n
    manu, o = read_pstr(b, o)
    model, o = read_pstr(b, o)
    dver, o = read_pstr(b, o)
    return {"vendor_ext": vext, "vendor_desc": vdesc, "mode": mode, "ops": arrays[0], "events": arrays[1],
            "props": arrays[2], "model": model, "version": dver}


def parse_object_info(b):
    storage, fmt, _, size = struct.unpack_from("<IHHI", b, 0)
    parent, = struct.unpack_from("<I", b, 38)
    name, _ = read_pstr(b, 52)
    return {"storage": storage, "format": fmt, "size": size, "parent": parent, "name": name}


def container(kind, code, tid, params=(), payload=b""):
    body = struct.pack(f"<{len(params)}I", *params) if kind == CMD else payload
    return struct.pack("<IHHI", 12 + len(body), kind, code, tid) + body


class PtpError(Exception):
    pass


class Camera:
    def __init__(self):
        import usb.core
        import usb.util
        self.usb = usb
        dev = usb.core.find(custom_match=lambda d: any(i.bInterfaceClass == 6 for c in d for i in c))
        if dev is None:
            raise PtpError("no PTP camera on USB: Setup menu -> USB connection = PTP, cable in, camera on")
        self.dev = dev
        cfg = dev.get_active_configuration()
        intf = next(i for i in cfg if i.bInterfaceClass == 6)
        try:
            if dev.is_kernel_driver_active(intf.bInterfaceNumber):
                dev.detach_kernel_driver(intf.bInterfaceNumber)
        except (NotImplementedError, usb.core.USBError):
            pass
        ep = lambda d, t: usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(
            e.bEndpointAddress) == d and usb.util.endpoint_type(e.bmAttributes) == t)
        self.ep_out = ep(usb.util.ENDPOINT_OUT, usb.util.ENDPOINT_TYPE_BULK)
        self.ep_in = ep(usb.util.ENDPOINT_IN, usb.util.ENDPOINT_TYPE_BULK)
        self.tid = 0
        self.session = False

    def _write(self, data):
        self.ep_out.write(data, timeout=10_000)
        if len(data) % self.ep_out.wMaxPacketSize == 0:
            self.ep_out.write(b"", timeout=10_000)   # zero-length packet ends a transfer of full packets

    def _read_container(self, timeout=10_000):
        buf = bytes(self.ep_in.read(0x10000, timeout=timeout))
        length, = struct.unpack_from("<I", buf, 0)
        while len(buf) < length:
            buf += bytes(self.ep_in.read(min(0x100000, length - len(buf) + 512), timeout=timeout))
        length, kind, code, tid = struct.unpack_from("<IHHI", buf, 0)
        return kind, code, buf[12:length]

    def call(self, name, params=(), send=None, timeout=10_000):
        """one transaction: returns (response params, received data)"""
        code = OP[name]
        if code not in ALLOWED:
            raise PtpError(f"{name} is not allowed")
        if name != "OpenSession":
            self.tid += 1
        self._write(container(CMD, code, self.tid, params))
        if send is not None:
            self._write(container(DATA, code, self.tid, payload=send))
        data = b""
        while True:
            kind, rcode, body = self._read_container(timeout)
            if kind == DATA:
                data += body
            elif kind == RESP:
                if rcode != OK:
                    raise PtpError(f"{name}: response 0x{rcode:04x}")
                return struct.unpack(f"<{len(body) // 4}I", body[:len(body) // 4 * 4]), data

    def open(self):
        self.tid = 0
        try:
            self.call("OpenSession", (1,))
        except PtpError as e:
            if "0x201e" not in str(e):   # session already open
                raise
        self.session = True
        return self

    def close(self):
        if self.session:
            try:
                self.call("CloseSession")
            except Exception:
                pass
        self.usb.util.dispose_resources(self.dev)

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()

    # --- files ---
    def storages(self):
        _, d = self.call("GetStorageIDs")
        n, = struct.unpack_from("<I", d, 0)
        return list(struct.unpack_from(f"<{n}I", d, 4))

    def tree(self):
        """{path: (handle, info)} of everything on the card, paths upper-cased with '/'"""
        out = {}
        for sid in self.storages():
            _, d = self.call("GetObjectHandles", (sid, 0, 0))
            n, = struct.unpack_from("<I", d, 0)
            infos = {h: parse_object_info(self.call("GetObjectInfo", (h,))[1])
                     for h in struct.unpack_from(f"<{n}I", d, 4)}
            for h, inf in infos.items():
                parts, p = [inf["name"]], inf["parent"]
                while p in infos:
                    parts.append(infos[p]["name"])
                    p = infos[p]["parent"]
                out["/".join(reversed(parts)).upper()] = (h, inf)
        return out

    def get(self, path, tree=None):
        tree = tree or self.tree()
        h, _ = tree[path.upper().strip("/")]
        return self.call("GetObject", (h,), timeout=60_000)[1]

    def put(self, data, path, tree=None):
        path = path.upper().strip("/")
        if not path.startswith(DELETE_OK):   # never a firmware file (FWDC*.BIN in the card root) or DCIM
            raise PtpError(f"refusing to write {path}: only under {DELETE_OK}")
        tree = tree or self.tree()
        folder, _, name = path.rpartition("/")
        if path in tree:
            self.delete(path, tree)
        if folder and folder not in tree:
            raise PtpError(f"no folder {folder} on the card (make it with a card reader once)")
        storage = tree[folder][1]["storage"] if folder else self.storages()[0]
        parent = tree[folder][0] if folder else 0xFFFFFFFF
        self.call("SendObjectInfo", (storage, parent), send=object_info(storage, parent, name, len(data)))
        self.call("SendObject", send=data, timeout=60_000)

    def delete(self, path, tree=None):
        path = path.upper().strip("/")
        if not path.startswith(DELETE_OK):
            raise PtpError(f"refusing to delete {path}: only {DELETE_OK}")
        tree = tree or self.tree()
        self.call("DeleteObject", (tree[path][0], 0))


def agent_do(cam, commands, timeout=30.0):
    """write KPHB/AGENT.IN, wait for the agent's KPHB/AGENT.OUT of this batch"""
    batch = int(time.time()) % 1_000_000
    tree = cam.tree()
    if "KPHB/AGENT.OUT" in tree:
        cam.delete("KPHB/AGENT.OUT", tree)
        tree = cam.tree()
    cam.put(("\r\n".join([f"id {batch}", *commands]) + "\r\n").encode(), "KPHB/AGENT.IN", tree)
    end = time.time() + timeout
    while time.time() < end:
        time.sleep(0.5)
        tree = cam.tree()   # shortcut: relists the whole card each poll; fine for a few hundred files
        if "KPHB/AGENT.OUT" in tree:
            text = cam.get("KPHB/AGENT.OUT", tree).decode("latin-1")
            if text.startswith(f"id {batch}"):
                return text
    raise PtpError("no AGENT.OUT from the agent: launcher card with AGENT.KPHB? (or the camera does not show "
                   "files it wrote itself over PTP until reconnected: unplug and plug the cable, then ./kp usb get "
                   "KPHB/AGENT.OUT -)")


def selftest():
    oi = object_info(0x10001, 7, "SOUND.LOG", 123)
    p = parse_object_info(oi)
    assert p == {"storage": 0x10001, "format": 0x3000, "size": 123, "parent": 7, "name": "SOUND.LOG"}, p
    c = container(CMD, 0x1002, 0, (1,))
    assert c == bytes.fromhex("10000000 0100 0210 00000000 01000000".replace(" ", "")), c.hex()
    assert read_pstr(pstr("AB"), 0) == ("AB", 7)
    assert all(OP[n] not in (0x100F, 0x9002, 0x900A, 0x97FF, 0x1016) for n in OP)
    try:
        Camera.put(None, b"", "FWDC232B.BIN", tree={})
        raise AssertionError("put outside KPHB/ must be refused")
    except PtpError:
        pass
    print("kp_usb selftest ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["info", "ls", "get", "put", "logs", "do", "sync", "remote", "selftest"])
    ap.add_argument("args", nargs="*")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    try:
        with Camera() as cam:
            if a.cmd == "info":
                d = cam.dev
                print(f"USB {d.idVendor:04x}:{d.idProduct:04x}", cam.usb.util.get_string(d, d.iProduct))
                di = parse_device_info(cam.call("GetDeviceInfo")[1])
                print(f"{di['model']} fw {di['version']}, vendor ext 0x{di['vendor_ext']:08x}")
                print("operations:", " ".join(f"{o:04x}" for o in di["ops"]))
                print("events:    ", " ".join(f"{o:04x}" for o in di["events"]))
                print("properties:", " ".join(f"{o:04x}" for o in di["props"]))
                for sid in cam.storages():
                    _, s = cam.call("GetStorageInfo", (sid,))
                    cap, free = struct.unpack_from("<QQ", s, 6)   # type, fs type, access: 3 x u16
                    print(f"storage 0x{sid:08x}: {cap / 1e9:.1f} GB, {free / 1e9:.1f} GB free")
            elif a.cmd == "ls":
                pre = (a.args[0].upper().strip("/") + "/") if a.args else ""
                for path, (_, inf) in sorted(cam.tree().items()):
                    if path.startswith(pre):
                        print(f"{'<dir>' if inf['format'] == FOLDER else inf['size']:>10}  {path}")
            elif a.cmd == "get":
                data = cam.get(a.args[0])
                dst = a.args[1] if len(a.args) > 1 else Path(a.args[0]).name
                if dst == "-":
                    sys.stdout.write(data.decode("latin-1"))
                else:
                    Path(dst).write_bytes(data)
                    print(f"{a.args[0]} -> {dst} ({len(data)} bytes)")
            elif a.cmd == "put":
                src, dst = Path(a.args[0]), a.args[1]
                tree = cam.tree()
                cam.put(src.read_bytes(), dst, tree)
                back = cam.get(dst)
                assert back == src.read_bytes(), "read-back differs"
                print(f"{src} -> {dst} ({len(back)} bytes, read back ok)")
            elif a.cmd == "logs":
                tree = cam.tree()
                for path in sorted(p for p in tree if p.startswith("KPHB/") and p.endswith(".LOG")):
                    print(f"===== {path}")
                    print(cam.get(path, tree).decode("latin-1").rstrip())
            elif a.cmd == "remote":
                # PtpSetPentaxVendorMode::Execute 0x40a231c4: P3 = on/off, P4 = 2 special, P5 != 1 also sends
                # camera command (0, 9, 2); internal remote-mode commands only, undone by off or unplugging
                on = 1 if a.args[:1] == ["on"] else 0
                cam.call("SetPentaxVendorMode", (0, 0, on, 0, 0))
                di = parse_device_info(cam.call("GetDeviceInfo")[1])
                print(f"remote {'on' if on else 'off'}; operations now:", " ".join(f"{o:04x}" for o in di["ops"]))
            elif a.cmd == "do":
                print(agent_do(cam, a.args).rstrip())
            elif a.cmd == "sync":
                tree = cam.tree()
                for src, dst in SYNC.items():
                    data = (KPHB_DIR / src).read_bytes() if (KPHB_DIR / src).exists() else None
                    if data is None or dst.rpartition("/")[0] not in tree:
                        continue
                    if dst in tree and tree[dst][1]["size"] == len(data) and cam.get(dst, tree) == data:
                        print(f"same     {dst}")
                        continue
                    cam.put(data, dst, tree)
                    tree = cam.tree()
                    if cam.get(dst, tree) != data:
                        raise PtpError(f"{dst}: read-back differs, fix it with a card reader before restarting")
                    print(f"updated  {dst} ({len(data)} bytes, read back ok)")
                print("restart the camera to load new resident apps (menu, agent, patcher); apps load on start")
    except PtpError as e:
        sys.exit(f"kp usb: {e}")
    except Exception as e:   # usb.core.USBError: access rights or a desktop daemon holding the camera
        if "Access denied" in str(e) or "Errno 13" in str(e):
            sys.exit("kp usb: no access to the USB device; see README (udev rule) or close apps that grab cameras")
        raise


if __name__ == "__main__":
    main()
