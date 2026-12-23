"""Full control of the real Pentax KP over USB (PTP) without removing the SD card.

When AGENT.KPHB is running on the camera (zero-flash launcher card), plugging in the USB cable
automatically starts USB PTP (PID 0x017f, never MSC) while the camera keeps working normally
(live view, menus, shooting), and registers custom KPHB PTP opcodes (0x9F00..0x9F0A) alongside
the stock PTP and Pentax Vendor Mode (Image Transmitter) operations.

Commands:
  ./kp usb info                              device info, storage, and live KPHB agent status
  ./kp usb ls [PATH]                         list ANY dir (default C:\\KPHB; supports C:\\, A:\\, E:\\)
  ./kp usb get REMOTE [LOCAL|-]              download any file (LOCAL '-' prints to stdout)
  ./kp usb put LOCAL REMOTE                  upload anywhere on the card, read-back verify (never FWDC*)
  ./kp usb rm REMOTE                         delete a file anywhere on the card (never FWDC*)
  ./kp usb mkdir REMOTE                      create a directory anywhere on the card
  ./kp usb sync                              sync built KPHB apps/loader/agent/patcher over PTP
  ./kp usb logs                              print all C:\\KPHB\\*.LOG files
  ./kp usb fwlog [--follow]                  stream live firmware Log() buffer from RAM
  ./kp usb do "press menu" "sleep 300" ...   run agent commands synchronously over PTP
  ./kp usb key NAME [MS]                     press a camera button (menu, ok, live, sws, swr, ...)
  ./kp usb dial fd|rd|md|sfd VAL             turn a dial (fd/rd +/-1, md/sfd position)
  ./kp usb shell CMD [ARGS...]               run any Pentax debug shell command & print stdout
  ./kp usb setting get ID | set ID VAL       read/write one setting byte (ID < 0x2F8), old value journaled
  ./kp usb setting undo | dump [FILE]        undo the last set from the journal | save all 0x2F8 settings
  ./kp usb run PATH | spawn PATH             execute or toggle a background .kphb app
  ./kp usb peek ADDR LEN [-o FILE]           read RAM / MMIO (hex dump or raw file)
  ./kp usb poke ADDR DATA [--u32] [--lcd]    write RAM + cache sync (live hot-patch)
  ./kp usb screen OUT.png [--layer ...] [--half]  grab live LCD (composite|osd1|osd0|lv) to PNG (--half: LV at half size)
  ./kp usb bench-feed [--seconds N] [--flags F] [--half]  KPHB_FRAME feed speed (FPS, MB/s, OSD cache hits)
  ./kp usb remote on|off                     toggle Pentax Vendor Mode (Image Transmitter tether)
  ./kp usb condition [-o FILE]               dump Pentax GetAllCondition (0x900F)
  ./kp usb exposure                          mode, shutter, aperture, ISO, EV, battery (read-only)
  ./kp usb shoot [--tether] [--force]        take a shot (agent sws+swr, or --tether 0x9011); USB needs --force
  ./kp usb focus STEPS                       focus step via Pentax FocusControl (0x9016)
  ./kp usb msc-sync [DIR]                    initial/recovery deploy to an MSC-mounted SD card
  ./kp usb msc-logs [DIR]                    read KPHB/*.LOG from an MSC-mounted SD card
  ./kp usb selftest                          offline encode/decode/safety checks
  ./kp usb --emu SOCKET CMD ...              any command against the QEMU emulator link instead of USB
  ./kp emu-link [qemu view options]          boot QEMU with the launcher card and the emulator link; prints SOCKET
"""
import argparse
import re
import filecmp
import shutil
import struct
import sys
import time
from pathlib import Path

KPHB_DIR = Path(__file__).resolve().parents[1] / "mods/assets/kphb"
SYNC = {
    "loader_ram.bin": "C:\\KPHB\\LOADER.BIN",
    "menu.kphb":      "C:\\KPHB\\MENU.KPH",
    "agent.kphb":     "C:\\KPHB\\AGENT.KPH",
    "patcher.kphb":   "C:\\KPHB\\PATCHER.KPH",
    "hello.kphb":     "C:\\KPHB\\APPS\\HELLO.KPH",
    "lvhist.kphb":    "C:\\KPHB\\APPS\\LVHIST.KPH",
    "doom.kphb":      "C:\\KPHB\\APPS\\DOOM.KPH",
    "usbconn.kphb":   "C:\\KPHB\\APPS\\USBCONN.KPH",
    "mjpeg.kphb":     "C:\\KPHB\\APPS\\MJPEG.KPH",
    "livend.kphb":    "C:\\KPHB\\APPS\\LIVEND.KPH",
    "focstack.kphb":  "C:\\KPHB\\APPS\\FOCSTACK.KPH",
    "staraf.kphb":    "C:\\KPHB\\APPS\\STARAF.KPH",
    "fwlog.kphb":     "C:\\KPHB\\APPS\\FWLOG.KPH",
    "snap.kphb":      "C:\\KPHB\\APPS\\SNAP.KPH",
    "motion.kphb":    "C:\\KPHB\\APPS\\MOTION.KPH",
    "timelaps.kphb":  "C:\\KPHB\\APPS\\TIMELAPS.KPH",
    "startrail.kphb": "C:\\KPHB\\APPS\\STARTRL.KPH",
}

CMD, DATA, RESP, EVENT = 1, 2, 3, 4
OK = 0x2001
OP = {
    # Standard PTP
    "GetDeviceInfo": 0x1001, "OpenSession": 0x1002, "CloseSession": 0x1003,
    "GetStorageIDs": 0x1004, "GetStorageInfo": 0x1005, "GetObjectHandles": 0x1007,
    "GetObjectInfo": 0x1008, "GetObject": 0x1009, "DeleteObject": 0x100B,
    "SendObjectInfo": 0x100C, "SendObject": 0x100D, "GetDevicePropDesc": 0x1014,
    "GetDevicePropValue": 0x1015, "GetPartialObject": 0x101B,
    # Pentax Vendor Mode (Image Transmitter tether)
    "SetPentaxVendorMode": 0x9001, "GetLiveViewFrameData": 0x9006,
    "GetAllCondition": 0x900F, "InitiatePentaxCapture": 0x9011,
    "TerminatePentaxCapture": 0x9012, "FocusControl": 0x9016,
    "FocusControlNew": 0x9017,
    # Custom KPHB RAM-resident operations (registered by AGENT.KPHB)
    "KphbInfo":    0x9F00,
    "KphbPeek":    0x9F01,
    "KphbPoke":    0x9F02,
    "KphbCmd":     0x9F03,
    "KphbCmdRes":  0x9F04,
    "KphbFsLs":    0x9F05,
    "KphbFsPath":  0x9F06,
    "KphbFsRead":  0x9F07,
    "KphbFsWrite": 0x9F08,
    "KphbLog":     0x9F09,
    "KphbFrame":   0x9F0A,
}
ALLOWED = set(OP.values())
FOLDER = 0x3001
KPHB_MAGIC = 0x4248504B  # "KPHB"

INFO_FMT = "<24I"
INFO_FIELDS = (
    "magic", "proto_ver", "api_ver", "ticks_ms",
    "gui_mode", "usb_state", "usb_auto", "log_seq",
    "osd1_sa", "osd1_w", "osd1_h", "osd1_pitch",
    "osd0_sa", "osd0_aren", "osd0_isize", "osd0_pitch",
    "main_ysa", "main_trg", "main_idt", "main_isize",
    "main_yhga", "main_csa", "board_ver", "send_buf_max",
)

MODE_NAMES = {
    1: "StatusScreen", 2: "ShootingGuide", 3: "LiveView", 4: "InstantReview",
    74: "Menu", 190: "Playback", 191: "PlaybackZoom",
}


def norm_cam_path(p: str) -> str:
    """Normalize a camera path like 'KPHB/SOUND.LOG' or 'C:\\KPHB\\SOUND.LOG' -> 'C:\\KPHB\\SOUND.LOG'."""
    p = p.strip().replace("/", "\\")
    if len(p) >= 2 and p[1] == ":":
        if len(p) == 2:
            return p[0].upper() + ":\\"
        return p[0].upper() + p[1:]
    p = p.lstrip("\\")
    return "C:\\" + p


BLOCKED_SHELL_PREFIXES = (
    "MED_NF", "MED_MW", "MED_MRW", "MED_MINIT", "MED_DEL", "MED_FW", "MED_FP",
    "MED_RM", "MED_COPY", "MED_UTEST", "MED_DMTEST",
    "SYS_WRITE", "SYS_VENDOR", "SYS_CC", "SYS_CRASH",
    "SYS_RCF", "SYS_SCRIPT", "SYS_REG", "SYS_DMACOPY", "SYS_DMAFILL", "SYS_GPIO", "SYS_CHIPSEL",
    "SYS_COPYINFO", "MED_MKDIR", "MED_FOPEN",
)
BLOCKED_SHELL_SUBSTRS = ("FORMAT", "FWUP", "NAND", "EEPROM", "FLASH")


def check_shell_cmd(cmdline: str) -> str:
    s = cmdline.strip()
    if not s:
        raise PtpError("empty shell command")
    tok = s.split()[0].upper()
    # The firmware's shell unquotes a word: "MED_mwrite" with the quotes would pass as a name below
    if tok[0] in "\"'" or any(tok.startswith(p) for p in BLOCKED_SHELL_PREFIXES) or any(k in tok for k in BLOCKED_SHELL_SUBSTRS):
        raise PtpError(f"refusing potentially persistent/destructive shell command: {tok}")
    return s


def stock_key(cam_path: str) -> str:
    """'C:\\KPHB\\A.LOG', 'KPHB/A.LOG' -> 'KPHB/A.LOG', the key of `Ptp.tree()`; stock PTP shows only the card (C:)."""
    cp = norm_cam_path(cam_path)
    if not cp.upper().startswith("C:\\"):
        raise PtpError(f"{cp}: stock PTP shows only the SD card (C:); start AGENT.KPHB for A:/E:")
    return cp[3:].replace("\\", "/").upper()


def check_write_path(cam_path: str) -> str:
    cp = norm_cam_path(cam_path)
    up = cp.upper()
    if not up.startswith("C:\\"):
        raise PtpError(f"refusing to modify non-SD path {cp}")
    if any(part.startswith("FWDC") for part in up.split("\\")):
        raise PtpError(f"refusing to touch firmware file {cp}")
    return cp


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
    """ObjectInfo dataset (PTP 1.0 5.5.2) for SendObjectInfo."""
    return (struct.pack("<IHHIHIIIIIIIHII", storage, fmt, 0, size, 0, 0, 0, 0, 0, 0, 0, parent, 0, 0, 0)
            + pstr(name) + pstr("") + pstr("") + pstr(""))


def parse_device_info(b):
    """DeviceInfo dataset (PTP 1.0 5.5.1); serial number omitted."""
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
    return {
        "vendor_ext": vext, "vendor_desc": vdesc, "mode": mode,
        "ops": arrays[0], "events": arrays[1], "props": arrays[2],
        "model": model, "version": dver,
    }


def parse_object_info(b):
    storage, fmt, _, size = struct.unpack_from("<IHHI", b, 0)
    parent, = struct.unpack_from("<I", b, 38)
    name, _ = read_pstr(b, 52)
    return {"storage": storage, "format": fmt, "size": size, "parent": parent, "name": name}


def parse_kphb_info(b):
    if len(b) < struct.calcsize(INFO_FMT):
        raise PtpError(f"short KPHB_INFO ({len(b)} B)")
    vals = struct.unpack_from(INFO_FMT, b, 0)
    d = dict(zip(INFO_FIELDS, vals))
    if d["magic"] != KPHB_MAGIC:
        raise PtpError(f"bad KPHB_INFO magic 0x{d['magic']:08x}")
    return d


# KPHB_FRAME (0x9F0A): 48-byte header, then LV NV12, OSD0, OSD1 (docs/usb-live.md, "KPHB_FRAME")
FRAME_MAGIC = 0x4D52464B  # "KFRM"
FRAME_FMT = "<12I"
FRAME_FIELDS = (
    "magic", "flags", "ticks_ms", "gui_mode", "lv_wh", "lv_len",
    "osd0_wh", "osd0_hash", "osd0_len", "osd1_wh", "osd1_hash", "osd1_len",
)


def rle_normalize(raw: bytes) -> bytes:
    """What rle_decode(rle_encode(raw)) returns: transparent 0x01000000 pixels become 0."""
    return struct.pack(f"<{len(raw) // 4}I", *(0 if w == 0x01000000 else w for w in struct.unpack(f"<{len(raw) // 4}I", raw)))


def rle_encode(raw: bytes) -> bytes | None:
    """Mirror of the agent's osd_rle(): returns None when the stream would not be smaller than raw.
    Transparent = 0x00000000 or 0x01000000 (the firmware's OSD clear colour), decoded as 0."""
    words = [0 if w == 0x01000000 else w for w in struct.unpack(f"<{len(raw) // 4}I", raw)]
    out, i, n = [], 0, len(words)
    while i < n:
        j = i
        if words[i] == 0:
            while j < n and words[j] == 0:
                j += 1
            out.append(0x80000000 | (j - i))
        else:
            while j < n and words[j] != 0:
                j += 1
            out.append(j - i)
            out.extend(words[i:j])
        i = j
    return struct.pack(f"<{len(out)}I", *out) if len(out) < n else None


def rle_decode(data: bytes, npix: int) -> bytes:
    out, o = bytearray(), 0
    while o < len(data):
        tag, = struct.unpack_from("<I", data, o)
        o += 4
        n = tag & 0x7FFFFFFF
        if tag & 0x80000000:
            out += bytes(4 * n)
        else:
            out += data[o:o + 4 * n]
            o += 4 * n
    if len(out) != 4 * npix:
        raise PtpError(f"KPHB_FRAME RLE decodes to {len(out)} B, expected {4 * npix}")
    return bytes(out)


def parse_frame(b: bytes, decode: bool = True) -> dict:
    """Header dict plus 'lv' (packed NV12), 'osd0', 'osd1' (RGBA, RLE decoded) or None when not sent."""
    if len(b) < 48:
        raise PtpError(f"short KPHB_FRAME ({len(b)} B)")
    d = dict(zip(FRAME_FIELDS, struct.unpack_from(FRAME_FMT, b, 0)))
    if d["magic"] != FRAME_MAGIC:
        raise PtpError(f"bad KPHB_FRAME magic 0x{d['magic']:08x}")
    if 48 + d["lv_len"] + d["osd0_len"] + d["osd1_len"] != len(b):
        raise PtpError(f"KPHB_FRAME lengths do not add up to {len(b)} B")
    d["bytes"] = len(b)
    o = 48
    d["lv"] = b[o:o + d["lv_len"]] if d["lv_len"] else None
    o += d["lv_len"]
    for i, name in enumerate(("osd0", "osd1")):
        n = d[f"{name}_len"]
        body = b[o:o + n]
        o += n
        wh = d[f"{name}_wh"]
        if n and decode and d["flags"] & (8 << i):
            body = rle_decode(body, (wh & 0xFFFF) * (wh >> 16))
        d[name] = body if n else None
    return d


def container(kind, code, tid, params=(), payload=b""):
    body = struct.pack(f"<{len(params)}I", *params) if kind == CMD else payload
    return struct.pack("<IHHI", 12 + len(body), kind, code, tid) + body


def hexdump(data: bytes, base: int = 0) -> str:
    lines = []
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        hx = " ".join(f"{b:02x}" for b in chunk)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        lines.append(f"  {base + i:08x}: {hx:<47s}  {asc}")
    return "\n".join(lines)


class PtpError(Exception):
    pass


class UsbLink:
    """PTP over USB bulk (pyusb): the real camera."""

    def __init__(self):
        import usb.core
        import usb.util
        self.usb = usb
        dev = usb.core.find(custom_match=lambda d: any(i.bInterfaceClass == 6 for c in d for i in c))
        if dev is None:
            raise PtpError(
                "no PTP camera on USB: boot camera with launcher card (AGENT.KPHB auto-starts PTP when cable "
                "is plugged in), or run Apps -> USB connect. If gvfs grabbed it: gio mount -u gphoto2://..."
            )
        self.dev = dev
        cfg = dev.get_active_configuration()
        intf = next(i for i in cfg if i.bInterfaceClass == 6)
        try:
            if dev.is_kernel_driver_active(intf.bInterfaceNumber):
                dev.detach_kernel_driver(intf.bInterfaceNumber)
        except (NotImplementedError, usb.core.USBError):
            pass
        ep = lambda d, t: usb.util.find_descriptor(
            intf, custom_match=lambda e: (
                usb.util.endpoint_direction(e.bEndpointAddress) == d
                and usb.util.endpoint_type(e.bmAttributes) == t
            ),
        )
        self.ep_out = ep(usb.util.ENDPOINT_OUT, usb.util.ENDPOINT_TYPE_BULK)
        self.ep_in = ep(usb.util.ENDPOINT_IN, usb.util.ENDPOINT_TYPE_BULK)

    def describe(self):
        prod = ""
        try:
            prod = self.usb.util.get_string(self.dev, self.dev.iProduct) or ""
        except Exception:
            pass
        return f"USB {self.dev.idVendor:04x}:{self.dev.idProduct:04x} {prod}"

    def send(self, data, timeout):
        self.ep_out.write(data, timeout=timeout)
        if len(data) % self.ep_out.wMaxPacketSize == 0:
            self.ep_out.write(b"", timeout=timeout)

    def recv(self, timeout):
        buf = bytes(self.ep_in.read(0x10000, timeout=timeout))
        length, = struct.unpack_from("<I", buf, 0)
        while len(buf) < length:
            buf += bytes(self.ep_in.read(min(0x100000, length - len(buf) + 512), timeout=timeout))
        return buf

    def close(self):
        self.usb.util.dispose_resources(self.dev)


class SocketLink:
    """PTP containers over the QEMU emulator link (qemu/hw/misc/kp-hostlink.c): the bytes USB bulk carries."""

    def __init__(self, path=None, sock=None):
        import socket
        self.path = path
        self.sock = sock or socket.socket(socket.AF_UNIX)
        if sock is None:
            try:
                self.sock.connect(str(path))
            except OSError as e:
                raise PtpError(f"no emulator link at {path} ({e}); start one with ./kp emu-link")

    def describe(self):
        return f"emulator link {self.path}"

    def send(self, data, timeout):
        self.sock.settimeout(timeout / 1000)
        self.sock.sendall(data)

    def _exact(self, buf):
        view, got = memoryview(buf), 0
        while got < len(buf):
            n = self.sock.recv_into(view[got:])
            if not n:
                raise PtpError("emulator link closed")
            got += n
        return buf

    def recv(self, timeout):
        self.sock.settimeout(timeout / 1000)
        head = self._exact(bytearray(4))
        length, = struct.unpack("<I", head)
        if length < 12:
            raise PtpError(f"emulator link: bad container length {length}")
        return bytes(head + self._exact(bytearray(length - 4)))

    def close(self):
        self.sock.close()


EMU_SOCKET = None  # --emu SOCKET: every Camera() talks to the emulator


class Camera:
    def __init__(self, link=None):
        self.link = link or (SocketLink(EMU_SOCKET) if EMU_SOCKET else UsbLink())
        self.tid = 0
        self.session = False
        self._kphb_checked = False
        self._kphb_ok = False

    def _write(self, data, timeout=15_000):
        self.link.send(data, timeout)

    def _read_container(self, timeout=15_000):
        buf = self.link.recv(timeout)
        length, kind, code, tid = struct.unpack_from("<IHHI", buf, 0)
        return kind, code, buf[12:length], tid

    def call(self, name, params=(), send=None, timeout=15_000):
        """Execute one PTP transaction; returns (response_params_tuple, received_data_bytes)."""
        code = OP[name]
        if code not in ALLOWED:
            raise PtpError(f"{name} is not allowed")
        if name != "OpenSession":
            self.tid += 1
        self._write(container(CMD, code, self.tid, params), timeout=timeout)
        if send is not None:
            self._write(container(DATA, code, self.tid, payload=send), timeout=timeout)
        data, stale = b"", 0
        while True:
            kind, rcode, body, tid = self._read_container(timeout=timeout)
            if tid != self.tid and kind in (DATA, RESP):
                # a leftover answer to an earlier, interrupted transaction: drop it so answers stay in step
                stale += 1
                if stale > 16:
                    raise PtpError(f"{name}: PTP answers out of step (tid {tid}, want {self.tid})")
                continue
            if kind == DATA:
                data += body
            elif kind == RESP:
                if rcode != OK:
                    raise PtpError(f"{name}: response 0x{rcode:04x}")
                n = len(body) // 4
                return struct.unpack(f"<{n}I", body[:n * 4]), data

    def open(self):
        self.tid = 0
        try:
            self.call("OpenSession", (1,))
        except PtpError as e:
            if "0x201e" not in str(e):
                raise
        self.session = True
        return self

    def close(self):
        if self.session:
            try:
                self.call("CloseSession")
            except Exception:
                pass
        self.link.close()

    def __enter__(self):
        return self.open()

    def __exit__(self, *exc):
        self.close()

    # --- Custom KPHB PTP operations (0x9F00..0x9F09) ---

    def kphb_info(self):
        """Return parsed KPHB_INFO dict if AGENT.KPHB custom ops are registered, else None."""
        try:
            _, data = self.call("KphbInfo")
            inf = parse_kphb_info(data)
            self._kphb_checked = True
            self._kphb_ok = True
            return inf
        except PtpError:
            self._kphb_checked = True
            self._kphb_ok = False
            return None

    def has_kphb(self) -> bool:
        if not self._kphb_checked:
            self.kphb_info()
        return self._kphb_ok

    def kphb_peek(self, addr: int, length: int, chunk_size: int = 0x80000) -> bytes:
        out = bytearray()
        off = 0
        while off < length:
            n = min(chunk_size, length - off)
            _, data = self.call("KphbPeek", (addr + off, n), timeout=30_000)
            if not data:
                raise PtpError(f"KphbPeek returned 0 bytes at 0x{addr + off:08x}")
            out.extend(data)
            off += len(data)
        return bytes(out)

    def kphb_poke(self, addr: int, data: bytes, flags: int = 1):
        # Send in 60 KB chunks (safe for 64 KB m_pcReceivingBuffer)
        chunk = 60_000
        for off in range(0, len(data), chunk):
            self.call("KphbPoke", (addr + off, flags), send=data[off:off + chunk], timeout=30_000)

    def kphb_cmd(self, lines: list[str], async_run: bool = False, timeout: float = 30.0) -> str:
        payload = ("\r\n".join(lines) + "\r\n").encode("latin-1")
        flags = 1 if async_run else 0
        rparams, _ = self.call("KphbCmd", (flags,), send=payload, timeout=int(timeout * 1000))
        if async_run:
            return ""
        # If command is still running (>15s), poll KphbCmdRes until state != 2
        if rparams and rparams[0] == 0xFFFFFFFF:
            end = time.time() + timeout
            while time.time() < end:
                time.sleep(0.1)
                rp, _ = self.call("KphbCmdRes", (0, 0))
                if len(rp) >= 2 and rp[1] in (0, 3):
                    break
        out = bytearray()
        off = 0
        while True:
            rp, chunk = self.call("KphbCmdRes", (off, 0x8000))
            out.extend(chunk)
            total = rp[0] if rp else len(out)
            off += len(chunk)
            if off >= total or not chunk:
                break
        return out.decode("latin-1", errors="replace")

    def kphb_fs_path(self, path: str, action: int = 0):
        cp = norm_cam_path(path)
        return self.call("KphbFsPath", (action,), send=cp.encode("latin-1"))[0]

    def kphb_fs_ls(self, path: str) -> list[tuple[str, int, str]]:
        self.kphb_fs_path(path, 0)
        _, data = self.call("KphbFsLs", timeout=30_000)
        entries = []
        for line in data.decode("latin-1", errors="replace").splitlines():
            parts = line.split("\t", 2)
            if len(parts) == 3:
                entries.append((parts[0], int(parts[1]), parts[2]))
        return entries

    def kphb_fs_stat(self, path: str) -> tuple[bool, int]:
        rp = self.kphb_fs_path(path, 3)
        return (bool(rp[0]), rp[1]) if len(rp) >= 2 else (False, 0)

    def kphb_fs_read(self, path: str, chunk_size: int = 0x40000) -> bytes:
        self.kphb_fs_path(path, 0)
        out = bytearray()
        off = 0
        while True:
            rp, chunk = self.call("KphbFsRead", (off, chunk_size), timeout=60_000)
            total = rp[0] if rp else 0
            out.extend(chunk)
            off += len(chunk)
            if off >= total or not chunk:
                break
        return bytes(out)

    def kphb_fs_write(self, path: str, data: bytes):
        cp = check_write_path(path)
        self.kphb_fs_path(cp, 0)
        chunk = 60_000
        if not data:
            self.call("KphbFsWrite", (0, 0), send=b"", timeout=60_000)
            return
        for off in range(0, len(data), chunk):
            mode = 0 if off == 0 else 1
            self.call("KphbFsWrite", (mode, off), send=data[off:off + chunk], timeout=60_000)

    def kphb_fs_delete(self, path: str):
        cp = check_write_path(path)
        self.kphb_fs_path(cp, 1)

    def kphb_fs_mkdir(self, path: str):
        cp = check_write_path(path)
        self.kphb_fs_path(cp, 2)

    def kphb_log(self, since_seq: int = 0, max_len: int = 32768) -> tuple[int, str]:
        rp, data = self.call("KphbLog", (since_seq & 0xFFFFFFFF, max_len))
        new_seq = rp[0] if rp else since_seq
        return new_seq, data.decode("latin-1", errors="replace")

    def kphb_frame(self, flags: int = 0x0F, osd0_hash: int = 0, osd1_hash: int = 0, decode: bool = True) -> dict:
        """One KPHB_FRAME (needs proto_ver >= 2); pass the last hashes back to skip unchanged OSD layers."""
        _, data = self.call("KphbFrame", (flags, osd0_hash, osd1_hash), timeout=30_000)
        return parse_frame(data, decode)

    # --- Stock PTP file helpers (fallback when AGENT.KPHB is not running) ---
    def storages(self):
        _, d = self.call("GetStorageIDs")
        n, = struct.unpack_from("<I", d, 0)
        return list(struct.unpack_from(f"<{n}I", d, 4))

    def tree(self):
        """{path: (handle, info)} of stock-visible PTP objects (usually DCIM/ only)."""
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

    def stock_get(self, path, tree=None):
        tree, key = tree or self.tree(), stock_key(path)
        if key not in tree:
            raise PtpError(f"{key} is not visible over stock PTP (start AGENT.KPHB for full FS access)")
        h, _ = tree[key]
        return self.call("GetObject", (h,), timeout=60_000)[1]

    def stock_put(self, data, path, tree=None):
        check_write_path(path)
        path = stock_key(path)
        tree = tree or self.tree()
        folder, _, name = path.rpartition("/")
        if path in tree:
            self.call("DeleteObject", (tree[path][0], 0))
        if folder and folder not in tree:
            raise PtpError(f"no folder {folder} visible over stock PTP (start AGENT.KPHB for full FS access)")
        storage = tree[folder][1]["storage"] if folder else self.storages()[0]
        parent = tree[folder][0] if folder else 0xFFFFFFFF
        self.call("SendObjectInfo", (storage, parent), send=object_info(storage, parent, name, len(data)))
        self.call("SendObject", send=data, timeout=60_000)


def encode_png_rgba(w: int, h: int, rgba: bytes) -> bytes:
    """Zero-dependency PNG encoder (8-bit RGBA) using stdlib zlib."""
    import zlib
    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    stride = w * 4
    raw = bytearray()
    for y in range(h):
        raw.append(0)  # filter type None
        raw.extend(rgba[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(bytes(raw), 1)) + chunk(b"IEND", b"")


def upscale2(w: int, h: int, rgba: bytes) -> bytes:
    """RGBA w x h -> 2w x 2h, each pixel repeated (a half size LV under the full size OSD)."""
    out = bytearray()
    for y in range(h):
        row, d = rgba[y * w * 4:(y + 1) * w * 4], bytearray(w * 8)
        for k in range(8):
            d[k::8] = row[k % 4::4]
        out += d + d
    return bytes(out)


LV_HALF = 0x20     # KPHB_FRAME P1: LV at half size (agent flags_out 0x80, lv_wh the sent size); older agents send it whole
LV_JPEG = 0x40     # KPHB_FRAME P1: LV HW JPEG compressed via JpegCodecPipeService (agent flags_out 0x100)
LV_IS_JPEG = 0x100


def decode_jpeg_rgba(jpeg: bytes) -> tuple[int, int, bytes]:
    """Decode a baseline JPEG (from KPHB_FRAME flags_out 0x100) to (w, h, RGBA bytes)."""
    try:
        from PIL import Image
        import io
        im = Image.open(io.BytesIO(jpeg)).convert("RGBA")
        return im.width, im.height, im.tobytes()
    except ImportError:
        import subprocess
        # Read dimensions via SOF0/SOF2 marker, decode RGBA via ImageMagick
        w = h = 0
        at = 2
        while at + 4 <= len(jpeg) and jpeg[at] == 0xFF:
            m = jpeg[at + 1]
            ln = (jpeg[at + 2] << 8) | jpeg[at + 3]
            if 0xC0 <= m <= 0xCF and m not in (0xC4, 0xC8, 0xCC) and at + 9 <= len(jpeg):
                h = (jpeg[at + 5] << 8) | jpeg[at + 6]
                w = (jpeg[at + 7] << 8) | jpeg[at + 8]
                break
            at += 2 + ln
        if not (w and h):
            raise PtpError("KPHB_FRAME JPEG: no SOF frame header")
        r = subprocess.run(["magick", "jpeg:-", "-depth", "8", "rgba:-"], input=jpeg, capture_output=True, check=True)
        return w, h, r.stdout


def grab_screen_png(cam: Camera, layer: str = "composite", half: bool = False, jpeg: bool = False) -> tuple[int, int, bytes]:
    """Capture LCD framebuffers via KPHB_FRAME (proto v2) or KPHB_INFO + KPHB_PEEK (v1); return (w, h, png)."""
    inf = cam.kphb_info()
    if inf is None:
        raise PtpError("screen capture requires AGENT.KPHB (KPHB_INFO 0x9F00)")
    flags = {"osd1": 0x0C, "osd0": 0x0A, "lv": 0x01}.get(layer, 0x0F) | (LV_JPEG if jpeg else LV_HALF if half else 0)
    fr = cam.kphb_frame(flags) if inf["proto_ver"] >= 2 else None

    W, H = 720, 480

    def read_rgba(sa, isize, pitch):
        w, h = isize & 0xFFFF, (isize >> 16) & 0xFFFF
        if not sa or w == 0 or h == 0 or pitch < w * 4 or w > 1024 or h > 768:
            return None
        raw = cam.kphb_peek(sa, pitch * h)
        if pitch == w * 4:
            return w, h, raw
        out = bytearray(w * h * 4)
        row = w * 4
        for y in range(h):
            out[y * row:(y + 1) * row] = raw[y * pitch:y * pitch + row]
        return w, h, bytes(out)

    def osd(name):
        if fr is not None:
            wh = fr[f"{name}_wh"]
            return None if fr[name] is None else (wh & 0xFFFF, wh >> 16, fr[name])
        if name == "osd1":
            return read_rgba(inf["osd1_sa"], (inf["osd1_h"] << 16) | inf["osd1_w"], inf["osd1_pitch"])
        return read_rgba(inf["osd0_sa"], inf["osd0_isize"], inf["osd0_pitch"])

    def read_lv():
        if fr is not None:
            if fr["lv"] is None:
                return None
            if fr["flags"] & LV_IS_JPEG:
                return decode_jpeg_rgba(fr["lv"])
            w, h = fr["lv_wh"] & 0xFFFF, fr["lv_wh"] >> 16
            yhga, y_raw, c_raw = w, fr["lv"], fr["lv"][w * h:]
        else:
            if (inf["main_trg"] & 3) != 3 or inf["main_idt"] != 4 or not inf["main_ysa"]:
                return None
            w = inf["main_isize"] & 0xFFFF
            h = (inf["main_isize"] >> 16) & 0xFFFF
            yhga = inf["main_yhga"]
            if w == 0 or h == 0 or yhga < w or w > 1024 or h > 768:
                return None
            y_raw = cam.kphb_peek(inf["main_ysa"], yhga * h)
            c_raw = cam.kphb_peek(inf["main_csa"], yhga * (h // 2)) if inf["main_csa"] else None
        out = bytearray(w * h * 4)
        for row in range(h):
            yo = row * yhga
            co = (row >> 1) * yhga if c_raw is not None else 0
            do = row * w * 4
            for col in range(w):
                yv = y_raw[yo + col]
                if c_raw is not None:
                    ci = co + (col & ~1)
                    cb = c_raw[ci] - 128
                    cr = c_raw[ci + 1] - 128
                    r = yv + ((359 * cr) >> 8)
                    g = yv - ((88 * cb + 183 * cr) >> 8)
                    b = yv + ((454 * cb) >> 8)
                    out[do]     = 0 if r < 0 else (255 if r > 255 else r)
                    out[do + 1] = 0 if g < 0 else (255 if g > 255 else g)
                    out[do + 2] = 0 if b < 0 else (255 if b > 255 else b)
                else:
                    out[do] = out[do + 1] = out[do + 2] = yv
                out[do + 3] = 255
                do += 4
        return w, h, bytes(out)

    if layer == "osd1":
        res = osd("osd1")
        if res is None:
            raise PtpError("OSD1 layer is disabled or invalid")
        w, h, buf = res
        return w, h, encode_png_rgba(w, h, buf)
    if layer == "osd0":
        res = osd("osd0")
        if res is None:
            raise PtpError("OSD0 layer is disabled or invalid")
        w, h, buf = res
        return w, h, encode_png_rgba(w, h, buf)
    if layer == "lv":
        res = read_lv()
        if res is None:
            raise PtpError("Main live-view layer is not active")
        w, h, buf = res
        return w, h, encode_png_rgba(w, h, buf)

    # Composite: black -> LV main -> OSD0 (if AREN) -> OSD1
    lv = read_lv()
    if lv is not None and lv[:2] == (W // 2, H // 2):
        lv = (W, H, upscale2(*lv))
    if lv is not None and lv[:2] == (W, H):
        canvas = bytearray(lv[2])
    else:
        canvas = bytearray(b"\x00\x00\x00\xff" * (W * H))

    def blend(fg_res):
        if fg_res is None or fg_res[:2] != (W, H):
            return
        fg = fg_res[2]
        for i in range(0, len(fg), 4):
            a = fg[i + 3]
            if a == 0:
                continue
            if a == 255:
                canvas[i:i + 3] = fg[i:i + 3]
            else:
                inv = 255 - a
                canvas[i]     = (fg[i]     * a + canvas[i]     * inv) // 255
                canvas[i + 1] = (fg[i + 1] * a + canvas[i + 1] * inv) // 255
                canvas[i + 2] = (fg[i + 2] * a + canvas[i + 2] * inv) // 255

    if fr is not None or inf["osd0_aren"] & 1:  # KPHB_FRAME sends OSD0 only while it is enabled
        blend(osd("osd0"))
    blend(osd("osd1"))
    return W, H, encode_png_rgba(W, H, bytes(canvas))


def find_msc_mount(explicit: str | None = None) -> Path:
    if explicit:
        p = Path(explicit)
        if not p.is_dir():
            raise PtpError(f"not a directory: {p}")
        return p
    for base in (Path("/run/media"), Path("/media"), Path("/mnt")):
        if not base.exists():
            continue
        for cand in base.rglob("KPHB"):
            if cand.is_dir():
                return cand.parent
    raise PtpError("no mounted KP SD card found (looked for KPHB/ under /run/media, /media, /mnt; pass path)")


def msc_sync(mount: Path):
    (mount / "KPHB/APPS").mkdir(parents=True, exist_ok=True)
    for src_name, cam_dst in SYNC.items():
        src = KPHB_DIR / src_name
        if not src.exists():
            continue
        rel = cam_dst.replace("C:\\", "").replace("\\", "/")
        dst = mount / rel
        if dst.exists() and filecmp.cmp(src, dst, shallow=False):
            print(f"same     {rel}")
            continue
        shutil.copy2(src, dst)
        if not filecmp.cmp(src, dst, shallow=False):
            raise PtpError(f"cmp mismatch after copying {rel}")
        print(f"updated  {rel} ({src.stat().st_size} bytes, cmp ok)")
    print("sync complete; run `sync && udisksctl unmount -b ... && udisksctl power-off -b ...` before unplugging")


def msc_logs(mount: Path):
    kphb = mount / "KPHB"
    if not kphb.is_dir():
        raise PtpError(f"no KPHB directory under {mount}")
    for p in sorted(kphb.glob("*.LOG")) + sorted(kphb.glob("*.log")):
        print(f"===== {p.name}")
        print(p.read_bytes().decode("latin-1", errors="replace").rstrip())


# The firmware has 0x2F8 one-byte settings and does not range-check the ID (docs/usb-live.md, "Settings").
SETTING_COUNT = 0x2F8
SETTING_JOURNAL = Path(__file__).resolve().parents[1] / "ext/settings-journal.tsv"


def check_setting(sid: int, val: int | None = None):
    if not 0 <= sid < SETTING_COUNT:
        raise PtpError(f"setting ID {sid:#x} out of range (0..{SETTING_COUNT - 1:#x})")
    if val is not None and not 0 <= val <= 0xFF:
        raise PtpError(f"setting value {val} out of range (one byte, 0..255)")


def parse_setting_get(out: str) -> int:
    m = re.search(r"ok 0x([0-9a-fA-F]{8})", out)
    if not m or int(m.group(1), 16) == 0xFFFFFFFF:
        raise PtpError(f"setting get failed: {out.strip()}")
    return int(m.group(1), 16) & 0xFF


def setting_get(cam, sid: int) -> int:
    check_setting(sid)
    return parse_setting_get(cam.kphb_cmd([f"setting get {sid:#x}"]))


def setting_set(cam, sid: int, val: int, journal: bool = True) -> int:
    """Set one setting, journal the old value first, read it back. Returns the old value."""
    check_setting(sid, val)
    old = setting_get(cam, sid)
    if old == val:
        return old
    if journal:
        SETTING_JOURNAL.parent.mkdir(exist_ok=True)
        with SETTING_JOURNAL.open("a") as f:
            f.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')}\t{sid:#x}\t{old}\t{val}\n")
    out = cam.kphb_cmd([f"setting set {sid:#x} {val}"])
    if "err" in out or setting_get(cam, sid) != val:
        raise PtpError(f"setting set {sid:#x} {val} failed: {out.strip()}")
    return old


# Exposure and battery (docs/usb-live.md "Exposure and battery"; the same as studio/server/src/exposure.rs, fw 1.31)
EXP_TV = {28: '30"', 31: '25"', 32: '20"', 33: '20"', 36: '15"', 39: '13"', 40: '10"', 41: '10"', 44: '8"', 47: '6"', 48: '6"', 49: '5"', 52: '4"', 55: '3"', 56: '3"', 57: '2.5"', 60: '2"', 63: '1.6"', 64: '1.5"', 65: '1.3"', 68: '1"', 71: '0.8"', 72: '0.7"', 73: '0.6"', 76: '0.5"', 79: '0.4"', 80: '0.3"', 81: '0.3"', 84: '1/4', 87: '1/5', 88: '1/6', 89: '1/6', 92: '1/8', 95: '1/10', 96: '1/10', 97: '1/13', 100: '1/15', 103: '1/20', 104: '1/20', 105: '1/25', 108: '1/30', 111: '1/40', 112: '1/45', 113: '1/50', 116: '1/60', 119: '1/80', 120: '1/90', 121: '1/100', 124: '1/125', 127: '1/160', 128: '1/180', 129: '1/200', 132: '1/250', 135: '1/320', 136: '1/350', 137: '1/400', 140: '1/500', 143: '1/640', 144: '1/750', 145: '1/800', 148: '1/1000', 151: '1/1250', 152: '1/1500', 153: '1/1600', 156: '1/2000', 159: '1/2500', 160: '1/3000', 161: '1/3200', 164: '1/4000', 167: '1/5000', 168: '1/6000', 169: '1/6400', 172: '1/8000', 175: '1/10000', 176: '1/12000', 177: '1/12800', 180: '1/16000', 184: '1/24000'}
EXP_AV = {68: '1.0', 71: '1.1', 72: '1.2', 73: '1.3', 76: '1.4', 79: '1.6', 80: '1.7', 81: '1.8', 84: '2.0', 87: '2.2', 88: '2.4', 89: '2.5', 92: '2.8', 95: '3.2', 96: '3.5', 97: '3.5', 100: '4.0', 103: '4.5', 104: '4.5', 105: '5.0', 108: '5.6', 111: '6.3', 112: '6.7', 113: '7.1', 116: '8.0', 119: '9.0', 120: '9.5', 121: '10', 124: '11', 127: '13', 128: '13', 129: '14', 132: '16', 135: '18', 136: '19', 137: '20', 140: '22', 143: '25', 144: '27', 145: '29', 148: '32', 151: '36', 152: '38', 153: '40', 156: '45', 159: '51', 160: '54', 161: '57', 164: '64', 167: '72', 168: '76', 169: '81', 172: '90'}
EXP_SV = {32: '100', 35: '125', 36: '140', 37: '160', 40: '200', 43: '250', 44: '280', 45: '320', 48: '400', 51: '500', 52: '560', 53: '640', 56: '800', 59: '1000', 60: '1100', 61: '1250', 64: '1600', 67: '2000', 68: '2200', 69: '2500', 72: '3200', 75: '4000', 76: '4500', 77: '5000', 80: '6400', 83: '8000', 84: '9000', 85: '10000', 88: '12800', 91: '16000', 92: '18000', 93: '20000', 96: '25600', 99: '32000', 100: '36000', 101: '40000', 104: '51200', 107: '64000', 108: '72000', 109: '80000', 112: '102400', 115: '128000', 116: '144000', 117: '160000', 120: '204800', 123: '256000', 124: '288000', 125: '320000', 128: '409600', 131: '512000', 132: '576000', 133: '640000', 136: '819200'}


def read_exposure(cam) -> dict:
    """Mode, shutter, aperture, ISO, EV, battery from the firmware's information services (KPHB_PEEK + one
    `setting get 0x69`); None where unknown."""
    u32 = lambda b, o: struct.unpack_from("<I", b, o)[0] if len(b) >= o + 4 else 0
    ram = lambda a: 0x40000000 <= a < 0x80000000
    reg = cam.kphb_peek(0x41049D84, 0x20)
    out = dict.fromkeys(("mode", "shutter", "aperture", "iso", "ev", "battery"))
    if u32(reg, 0) != 0x40E2AF58:
        return out

    def service(slot, vt, bufs, n):   # double buffer: two pointers, then the index (bit 15: use the other one)
        svc = u32(reg, slot)
        if not ram(svc):
            return None
        h = cam.kphb_peek(svc, bufs + 12)
        idx = u32(h, bufs + 8)
        buf = u32(h, bufs + 4 * ((~idx & 1) if idx & 0x8000 else (idx & 1)))
        return cam.kphb_peek(buf + 4, n) if u32(h, 0) == vt and ram(buf) else None

    def nearest(t, c):
        k = min(t, key=lambda k: abs(k - c))
        return t[k] if abs(k - c) <= 2 else None

    ae, md, bt = service(0x14, 0x40E167B4, 0xC, 0x40), service(0x10, 0x40E1CBD0, 0xC, 0x28), service(0x1C, 0x40E2A464, 4, 2)
    if bt:
        kind, level = bt[0] & 0xF, (bt[1] & 0xF) if bt[0] & 0xF == 3 else bt[1] >> 4
        out["battery"] = "DC" if kind == 4 else {5: 100, 4: 66, 6: 50, 3: 33, 2: 0}.get(level)
    if not (ae and md):
        return out
    prog, dial = md[0], md[0x12]
    out["mode"] = {2: "U1", 10: "U2", 11: "U3", 9: "U4", 8: "U5"}.get(dial) or next(
        (m for ps, m in (((0, 2, 3), "P"), ((1,), "AUTO"), ((4, 6), "Tv"), ((5, 7, 10), "Av"), ((8, 11), "M"),
                          ((9, 12), "B"), ((13, 14), "TAv"), ((15,), "Sv")) if prog in ps), None)
    out["shutter"] = "Bulb" if prog in (9, 12) else nearest(EXP_TV, ae[0x10])
    f = None if prog in (10, 11, 12) else nearest(EXP_AV, ae[0x11])
    out["aperture"] = f and f"F{f}"
    auto = True if prog in (3, 13, 14) else setting_get(cam, 0x69) != 0 if prog in (0, 1, 2, 4, 5, 6, 7, 10) else False
    n = nearest(EXP_SV, ae[0x12])
    out["iso"] = (f"AUTO {n}" if n else "AUTO") if auto else n
    xv = (ae[0x13] + ae[0x14]) & 0xFF
    if xv <= 128:
        v = 64 - xv
        out["ev"] = f"{'+' if v > 0 else '-' if v < 0 else ''}{abs(v) // 8}.{[0, 1, 3, 3, 5, 7, 8, 9][abs(v) % 8]}"
    return out


def bench_feed(cam, seconds: float, flags: int):
    inf = cam.kphb_info()
    if not inf or inf["proto_ver"] < 2:
        raise PtpError("bench-feed needs an agent with KPHB_FRAME (proto v2); run ./kp usb sync and restart")
    h0 = h1 = frames = nbytes = hits = asks = lv_wh = lv_jpg = 0
    t0 = time.perf_counter()
    while time.perf_counter() - t0 < seconds:
        fr = cam.kphb_frame(flags, h0, h1, decode=False)  # transfer only: RLE decode is the client's cost
        frames += 1
        nbytes += fr["bytes"]
        for i, name in enumerate(("osd0", "osd1")):
            if flags & (2 << i) and fr["flags"] & (0x20 << i):
                asks += 1
                hits += fr[f"{name}_len"] == 0
        if fr["lv_len"]:
            lv_wh = fr["lv_wh"]
            lv_jpg += bool(fr["flags"] & LV_IS_JPEG)
        h0, h1 = fr["osd0_hash"], fr["osd1_hash"]
    dt = time.perf_counter() - t0
    print(f"flags {flags:#x}: {frames} frames in {dt:.1f} s = {frames / dt:.1f} FPS, {1000 * dt / frames:.1f} ms/frame, "
          f"{nbytes / dt / 1e6:.1f} MB/s, {nbytes / frames / 1024:.0f} KB/frame, OSD cache hits {hits}/{asks}"
          + (f" ({100 * hits / asks:.0f}%)" if asks else "")
          + (f", LV {lv_wh & 0xFFFF}x{lv_wh >> 16}{' HW-JPEG' if lv_jpg else ''}" if lv_wh else ""))


def selftest():
    oi = object_info(0x10001, 7, "SOUND.LOG", 123)
    p = parse_object_info(oi)
    assert p == {"storage": 0x10001, "format": 0x3000, "size": 123, "parent": 7, "name": "SOUND.LOG"}, p
    c = container(CMD, 0x1002, 0, (1,))
    assert c == bytes.fromhex("10000000 0100 0210 00000000 01000000".replace(" ", "")), c.hex()
    assert read_pstr(pstr("AB"), 0) == ("AB", 7)
    assert all(OP[n] not in (0x100F, 0x9002, 0x900A, 0x97FF, 0x1016) for n in OP)
    assert norm_cam_path("KPHB/AGENT.KPHB") == "C:\\KPHB\\AGENT.KPHB"
    assert norm_cam_path("a:/cmd_dc.txt") == "A:\\cmd_dc.txt"
    assert stock_key("C:\\KPHB\\SOUND.LOG") == stock_key("kphb/sound.log") == "KPHB/SOUND.LOG"
    assert check_write_path("KPHB/APPS/DOOM.KPHB") == "C:\\KPHB\\APPS\\DOOM.KPHB"
    assert check_write_path("DCIM/100_PENT/IMGP0001.JPG") == "C:\\DCIM\\100_PENT\\IMGP0001.JPG"
    for bad in ("FWDC232B.BIN", "C:\\KPHB\\FWDC232B.BIN", "C:\\FWDC232B.BIN\\", "C:/FWDC232B.BIN/", "A:\\TEST.BIN"):
        try:
            check_write_path(bad)
            raise AssertionError(f"must refuse {bad}")
        except PtpError:
            pass
    for bad_sh in ("MED_nfformat", "med_nfdriveformat", "SYS_WriteHwDefectMem", "SYS_vendor 0", "foo_fwup"):
        try:
            check_shell_cmd(bad_sh)
            raise AssertionError(f"must refuse shell cmd {bad_sh}")
        except PtpError:
            pass
    assert check_shell_cmd("USB_status") == "USB_status"
    # KPHB_INFO round-trip
    raw_info = struct.pack(INFO_FMT, KPHB_MAGIC, 1, 2, 1234, 74, 1, 1, 99,
                           0x44000000, 720, 480, 2880, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 15, 0x800000)
    inf = parse_kphb_info(raw_info)
    assert inf["gui_mode"] == 74 and inf["send_buf_max"] == 0x800000 and inf["ticks_ms"] == 1234
    assert encode_png_rgba(2, 2, b"\xff\x00\x00\xff" * 4).startswith(b"\x89PNG\r\n\x1a\n")
    assert upscale2(2, 1, b"ABCDabcd") == b"ABCDABCDabcdabcd" * 2
    for bad in ((SETTING_COUNT, None), (-1, None), (0x2C3, 256)):
        try:
            check_setting(*bad)
            raise AssertionError(f"must refuse setting {bad}")
        except PtpError:
            pass
    check_setting(0x2F7, 255)
    assert parse_setting_get("setting ok 0x00000001 (1)") == 1
    # KPHB_FRAME: RLE format, fallback, header pack/unpack
    px = lambda *w: struct.pack(f"<{len(w)}I", *w)
    raw = px(0, 0x01000000, 0, 0, 5, 6, 0, 0, 0x01000000, 0)
    assert rle_encode(raw) == px(0x80000004, 2, 5, 6, 0x80000004)
    assert rle_decode(rle_encode(raw), 10) == rle_normalize(raw) == px(0, 0, 0, 0, 5, 6, 0, 0, 0, 0)
    assert rle_encode(px(1, 0, 2, 0)) is None and rle_encode(px(7, 8, 9)) is None  # not smaller -> raw
    osd0 = bytes(4 * 50) + px(0xFF00FF00, 0x80FFFFFF) + bytes(4 * 48)
    osd1 = px(*range(1, 101))
    rle0 = rle_encode(osd0)
    lv = bytes(range(6)) * 2  # 4x2 NV12: 8 B Y + 4 B UV
    hdr = struct.pack(FRAME_FMT, FRAME_MAGIC, 0x1 | 0x2 | 0x4 | 0x8 | 0x60, 1234, 3, (2 << 16) | 4, len(lv),
                      (10 << 16) | 10, 0xAB, len(rle0), (10 << 16) | 10, 0xCD, len(osd1))
    fr = parse_frame(hdr + lv + rle0 + osd1)
    assert fr["osd0"] == osd0 and fr["osd1"] == osd1 and fr["lv"] == lv and fr["osd0_hash"] == 0xAB, fr
    assert parse_frame(hdr + lv + rle0 + osd1, decode=False)["osd0"] == rle0
    for bad in (hdr[:40], hdr + lv):
        try:
            parse_frame(bad)
            raise AssertionError("must refuse a short KPHB_FRAME")
        except PtpError:
            pass
    # Emulator link: containers split across reads reassemble, sends go out unchanged
    import socket
    a, b = socket.socketpair()
    link = SocketLink("selftest", a)
    cmd, data = container(CMD, 0x9F0A, 5, (0xF, 1, 2)), container(DATA, 0x9F0A, 5, payload=bytes(range(256)) * 300)
    b.sendall(cmd[:3])
    b.sendall(cmd[3:] + data[:7])
    b.sendall(data[7:])
    assert link.recv(1000) == cmd and link.recv(1000) == data
    link.send(data, 1000)
    got = b""
    while len(got) < len(data):
        got += b.recv(1 << 16)
    assert got == data
    b.sendall(struct.pack("<I", 4))
    try:
        link.recv(1000)
        raise AssertionError("must refuse a container shorter than its header")
    except PtpError:
        pass
    b.close()
    try:
        link.recv(1000)
        raise AssertionError("must notice a closed link")
    except PtpError:
        pass
    link.close()
    print("kp_usb selftest ok")


def view_port(argv):
    """The `qemu view --port` in `argv` (both `--port N` and `--port=N`), else its default 8765."""
    p = argparse.ArgumentParser(add_help=False)
    p.add_argument("--port", type=int, default=8765)
    return p.parse_known_args(argv)[0].port


def emu_link(argv):
    """`./kp emu-link`: `qemu view` with the launcher card plus C:\\KPHB\\HOSTLINK.ON and the hostlink chardev."""
    import os
    root_dir = Path(__file__).resolve().parents[1]
    sys.path.insert(0, str(root_dir))
    from tools import kp_app
    base = Path(os.environ.get("KP_EMU_LINK_DIR") or root_dir / "ext/kp-app/emu-link")  # short dir: unix socket paths allow ~107 chars
    import socket
    from emu.targets.qemu import check_sock_path
    sock = base / "hostlink.sock"
    for name in ("hostlink.sock", "qmp.sock"):
        check_sock_path(base / name)
    # refuse before touching anything: the first link's sockets and card must stay as they are
    with socket.socket(socket.AF_UNIX) as probe:
        try:
            probe.connect(str(sock))
            sys.exit(f"emu-link already running ({sock} accepts connections); stop it first")
        except OSError:
            pass
    with socket.socket() as probe:
        probe.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            probe.bind(("127.0.0.1", view_port(argv)))
        except OSError as e:
            sys.exit(f"emu-link: the viewer port is busy ({e}); another ./kp view or emu-link?")
    root, sd = kp_app.prepare("launcher", base)
    (sd / "KPHB/HOSTLINK.ON").write_text("QEMU emulator link on (docs/usb-live.md)\r\n")
    sock.unlink(missing_ok=True)
    (base / "qmp.sock").unlink(missing_ok=True)
    print(f"emulator link: {sock}\n  ./kp usb --emu {sock} info", flush=True)
    view = [sys.executable, "-I", str(root_dir / "tools/kpemu.py"), "qemu", "view", "--exit-with-qemu", "--root", str(root), "--sdcard", str(sd),
            "--qemu-arg=-chardev", f"--qemu-arg=socket,id=hostlink,path={sock},server=on,wait=off",
            # a second QMP socket for KP Studio's emulator knobs (studio/server/src/knob.rs)
            "--qemu-arg=-qmp", f"--qemu-arg=unix:{base / 'qmp.sock'},server=on,wait=off"]
    os.execv(sys.executable, view + (argv if "--lens" in argv else ["--lens", "kaf", *argv]))


def parse_hex_or_int(s: str) -> int:
    return int(s, 0)


def main():
    cmds = [
        "info", "ls", "get", "put", "rm", "mkdir", "sync", "logs", "fwlog",
        "do", "key", "hold", "release", "dial", "shell", "setting", "run", "spawn",
        "peek", "poke", "screen", "remote", "condition", "shoot", "focus", "exposure",
        "bench-feed", "msc-sync", "msc-logs", "selftest", "emu-link",
    ]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--emu", metavar="SOCKET", help="talk to the QEMU emulator link (./kp emu-link) instead of USB")
    ap.add_argument("cmd", choices=cmds)
    ap.add_argument("args", nargs=argparse.REMAINDER)
    a = ap.parse_args()
    global EMU_SOCKET
    EMU_SOCKET = a.emu

    if a.cmd == "emu-link":
        return emu_link(a.args)
    if a.cmd == "selftest":
        return selftest()
    if a.cmd == "msc-sync":
        return msc_sync(find_msc_mount(a.args[0] if a.args else None))
    if a.cmd == "msc-logs":
        return msc_logs(find_msc_mount(a.args[0] if a.args else None))
    if a.cmd == "shoot" and not EMU_SOCKET and "--force" not in a.args:
        # the old agent left swr pressed: the KP's GUI stayed on mode 259 (docs/kp-shots.md, "Shutter over PTP")
        sys.exit("kp usb: shoot on the real KP is off until the agent's key fix is checked there; add --force to "
                 "shoot anyway (watch the camera; if it hangs, pull the battery)")

    try:
        with Camera() as cam:
            if a.cmd == "info":
                print(cam.link.describe())
                di = parse_device_info(cam.call("GetDeviceInfo")[1])
                print(f"{di['model']} fw {di['version']}, vendor ext 0x{di['vendor_ext']:08x}")
                print("stock ops :", " ".join(f"{o:04x}" for o in di["ops"]))
                inf = cam.kphb_info()
                if inf:
                    mname = MODE_NAMES.get(inf["gui_mode"], f"Mode_{inf['gui_mode']}")
                    print(f"KPHB agent: proto v{inf['proto_ver']}, api v{inf['api_ver']}, "
                          f"uptime {inf['ticks_ms']} ms, mode {inf['gui_mode']} ({mname})")
                    print(f"            usb_state={inf['usb_state']}, auto={inf['usb_auto']}, "
                          f"board=0x{inf['board_ver']:x}, send_buf={inf['send_buf_max'] // 1024} KB, "
                          f"log_seq={inf['log_seq']}")
                    print(f"            OSD1 0x{inf['osd1_sa']:08x} ({inf['osd1_w']}x{inf['osd1_h']} p={inf['osd1_pitch']}), "
                          f"OSD0 0x{inf['osd0_sa']:08x} (aren={inf['osd0_aren']}), "
                          f"LV 0x{inf['main_ysa']:08x} (trg={inf['main_trg']:#x} idt={inf['main_idt']})")
                else:
                    print("KPHB agent: not active (stock PTP only)")
                for sid in cam.storages():
                    _, s = cam.call("GetStorageInfo", (sid,))
                    cap, free = struct.unpack_from("<QQ", s, 6)
                    print(f"storage 0x{sid:08x}: {cap / 1e9:.1f} GB, {free / 1e9:.1f} GB free")

            elif a.cmd == "ls":
                target = a.args[0] if a.args else "C:\\KPHB"
                if cam.has_kphb():
                    for kind, sz, name in cam.kphb_fs_ls(target):
                        print(f"{'<dir>' if kind == 'D' else sz:>10}  {name}")
                else:
                    pre = (a.args[0].upper().strip("/") + "/") if a.args else ""
                    for path, (_, inf) in sorted(cam.tree().items()):
                        if path.startswith(pre):
                            print(f"{'<dir>' if inf['format'] == FOLDER else inf['size']:>10}  {path}")

            elif a.cmd == "get":
                if not a.args:
                    raise PtpError("usage: kp usb get REMOTE [LOCAL|-]")
                remote = a.args[0]
                dst = a.args[1] if len(a.args) > 1 else Path(remote.replace("\\", "/")).name
                data = cam.kphb_fs_read(remote) if cam.has_kphb() else cam.stock_get(remote)
                if dst == "-":
                    sys.stdout.write(data.decode("latin-1", errors="replace"))
                else:
                    Path(dst).write_bytes(data)
                    print(f"{remote} -> {dst} ({len(data)} bytes)")

            elif a.cmd == "put":
                sub = argparse.ArgumentParser(prog="kp usb put")
                sub.add_argument("local", type=Path)
                sub.add_argument("remote")
                sa = sub.parse_args(a.args)
                raw = sa.local.read_bytes()
                if cam.has_kphb():
                    cam.kphb_fs_write(sa.remote, raw)
                    back = cam.kphb_fs_read(sa.remote)
                else:
                    cam.stock_put(raw, sa.remote)
                    back = cam.stock_get(sa.remote)
                if back != raw:
                    raise PtpError(f"read-back mismatch for {sa.remote} (wrote {len(raw)}, read {len(back)})")
                print(f"{sa.local} -> {norm_cam_path(sa.remote)} ({len(back)} bytes, read back ok)")

            elif a.cmd == "rm":
                if not a.args:
                    raise PtpError("usage: kp usb rm REMOTE")
                cam.kphb_fs_delete(a.args[0])
                print(f"deleted {norm_cam_path(a.args[0])}")

            elif a.cmd == "mkdir":
                if not a.args:
                    raise PtpError("usage: kp usb mkdir REMOTE")
                cam.kphb_fs_mkdir(a.args[0])
                print(f"mkdir {norm_cam_path(a.args[0])}")

            elif a.cmd == "sync":
                if not cam.has_kphb():
                    raise PtpError("sync over PTP requires AGENT.KPHB (for first deploy use ./kp usb msc-sync)")
                # Ensure directories exist
                for d in ("C:\\KPHB", "C:\\KPHB\\APPS"):
                    try:
                        cam.kphb_fs_mkdir(d)
                    except PtpError:
                        pass
                for src_name, dst in SYNC.items():
                    src = KPHB_DIR / src_name
                    if not src.exists():
                        continue
                    data = src.read_bytes()
                    exists, sz = cam.kphb_fs_stat(dst)
                    if exists and sz == len(data) and cam.kphb_fs_read(dst) == data:
                        print(f"same     {dst}")
                        continue
                    cam.kphb_fs_write(dst, data)
                    if cam.kphb_fs_read(dst) != data:
                        raise PtpError(f"{dst}: read-back differs!")
                    print(f"updated  {dst} ({len(data)} bytes, read back ok)")
                print("restart the camera to reload resident apps (loader/menu/agent/patcher)")

            elif a.cmd == "logs":
                if cam.has_kphb():
                    for kind, _, name in sorted(cam.kphb_fs_ls("C:\\KPHB")):
                        if kind == "F" and name.upper().endswith(".LOG"):
                            print(f"===== C:\\KPHB\\{name}")
                            print(cam.kphb_fs_read(f"C:\\KPHB\\{name}").decode("latin-1", errors="replace").rstrip())
                else:
                    tree = cam.tree()
                    for path in sorted(p for p in tree if p.startswith("KPHB/") and p.endswith(".LOG")):
                        print(f"===== {path}")
                        print(cam.stock_get(path, tree).decode("latin-1", errors="replace").rstrip())

            elif a.cmd == "fwlog":
                sub = argparse.ArgumentParser(prog="kp usb fwlog")
                sub.add_argument("--follow", "-f", action="store_true")
                sa = sub.parse_args(a.args)
                if not cam.has_kphb():
                    raise PtpError("fwlog requires AGENT.KPHB")
                seq, txt = cam.kphb_log(0)
                if txt:
                    sys.stdout.write(txt)
                    sys.stdout.flush()
                if sa.follow:
                    try:
                        while True:
                            time.sleep(0.15)
                            seq, txt = cam.kphb_log(seq)
                            if txt:
                                sys.stdout.write(txt)
                                sys.stdout.flush()
                    except KeyboardInterrupt:
                        pass

            elif a.cmd == "do":
                if not a.args:
                    raise PtpError('usage: kp usb do "press menu" "sleep 300" ...')
                if not cam.has_kphb():
                    raise PtpError("do requires AGENT.KPHB")
                print(cam.kphb_cmd(a.args).rstrip())

            elif a.cmd in ("key", "hold", "release"):
                if not a.args:
                    raise PtpError(f"usage: kp usb {a.cmd} KEY [MS]")
                verb = "press" if a.cmd == "key" else a.cmd
                line = " ".join([verb, *a.args])
                print(cam.kphb_cmd([line]).rstrip())

            elif a.cmd == "dial":
                if len(a.args) < 2:
                    raise PtpError("usage: kp usb dial fd|rd|md|sfd VAL")
                print(cam.kphb_cmd([f"dial {a.args[0]} {a.args[1]}"]).rstrip())

            elif a.cmd == "shell":
                if not a.args:
                    raise PtpError("usage: kp usb shell CMD [ARGS...]")
                scmd = check_shell_cmd(" ".join(a.args))
                print(cam.kphb_cmd(["shell " + scmd]).rstrip())

            elif a.cmd == "setting":
                sub, rest = (a.args[0], a.args[1:]) if a.args else ("", [])
                if sub == "get" and len(rest) == 1:
                    sid = int(rest[0], 0)
                    v = setting_get(cam, sid)
                    print(f"{sid:#x} = {v} ({v:#04x})")
                elif sub == "set" and len(rest) == 2:
                    sid, val = int(rest[0], 0), int(rest[1], 0)
                    old = setting_set(cam, sid, val)
                    print(f"{sid:#x}: {old} -> {val} (read back ok; undo: ./kp usb setting undo)")
                elif sub == "undo" and not rest:
                    # shortcut: IDs < 0x1AE belong to the active user mode; undo with the same mode dial position
                    lines = SETTING_JOURNAL.read_text().splitlines() if SETTING_JOURNAL.exists() else []
                    if not lines:
                        raise PtpError(f"nothing to undo ({SETTING_JOURNAL})")
                    _, sid, old, new = lines[-1].split("\t")
                    setting_set(cam, int(sid, 0), int(old), journal=False)
                    SETTING_JOURNAL.write_text("".join(l + "\n" for l in lines[:-1]))
                    print(f"{sid}: {new} -> {old} (undone, {len(lines) - 1} left in journal)")
                elif sub == "dump" and len(rest) <= 1:
                    dst = Path(rest[0]) if rest else SETTING_JOURNAL.parent / time.strftime("settings-%Y%m%d-%H%M%S.bin")
                    dst.write_bytes(bytes(setting_get(cam, i) for i in range(SETTING_COUNT)))
                    print(f"{SETTING_COUNT} settings -> {dst}")
                else:
                    raise PtpError("usage: kp usb setting get ID | set ID VAL | undo | dump [FILE]")

            elif a.cmd in ("run", "spawn"):
                if not a.args:
                    raise PtpError(f"usage: kp usb {a.cmd} PATH")
                cp = norm_cam_path(a.args[0])
                print(cam.kphb_cmd([f"{a.cmd} {cp}"], async_run=(a.cmd == "run")).rstrip())

            elif a.cmd == "peek":
                sub = argparse.ArgumentParser(prog="kp usb peek")
                sub.add_argument("addr")
                sub.add_argument("length")
                sub.add_argument("-o", "--out", type=Path)
                sa = sub.parse_args(a.args)
                addr, length = parse_hex_or_int(sa.addr), parse_hex_or_int(sa.length)
                data = cam.kphb_peek(addr, length)
                if sa.out:
                    sa.out.write_bytes(data)
                    print(f"0x{addr:08x} ({len(data)} bytes) -> {sa.out}")
                else:
                    print(hexdump(data, addr))

            elif a.cmd == "poke":
                sub = argparse.ArgumentParser(prog="kp usb poke")
                sub.add_argument("addr")
                sub.add_argument("data", help="hex string (e.g. deadbeef), @file, or integer with --u32")
                sub.add_argument("--u32", action="store_true")
                sub.add_argument("--lcd", action="store_true", help="allow LCD MMIO 0x200Cxxxx")
                sa = sub.parse_args(a.args)
                addr = parse_hex_or_int(sa.addr)
                if sa.u32:
                    raw = struct.pack("<I", parse_hex_or_int(sa.data))
                elif sa.data.startswith("@"):
                    raw = Path(sa.data[1:]).read_bytes()
                else:
                    raw = bytes.fromhex(sa.data.replace(" ", ""))
                flags = 1 | (2 if sa.lcd else 0)
                cam.kphb_poke(addr, raw, flags=flags)
                back = cam.kphb_peek(addr, len(raw))
                print(f"poked {len(raw)} bytes at 0x{addr:08x} (readback {'match' if back == raw else 'DIFFERS'})")

            elif a.cmd == "screen":
                sub = argparse.ArgumentParser(prog="kp usb screen")
                sub.add_argument("out", type=Path)
                sub.add_argument("--layer", choices=("composite", "osd1", "osd0", "lv"), default="composite")
                sub.add_argument("--half", action="store_true", help="LV at half size (a quarter of the bytes)")
                sub.add_argument("--jpeg", action="store_true", help="LV hardware JPEG compressed on camera (~40 KB)")
                sa = sub.parse_args(a.args)
                w, h, png = grab_screen_png(cam, sa.layer, sa.half, sa.jpeg)
                sa.out.write_bytes(png)
                print(f"saved {sa.layer} {w}x{h} ({len(png)} bytes) -> {sa.out}")

            elif a.cmd == "bench-feed":
                sub = argparse.ArgumentParser(prog="kp usb bench-feed")
                sub.add_argument("--seconds", type=float, default=5.0)
                sub.add_argument("--flags", type=parse_hex_or_int, default=0x0F,
                                 help="1 LV, 2 OSD0, 4 OSD1, 8 RLE, 0x20 LV half, 0x40 LV HW JPEG (default 0xf)")
                sub.add_argument("--half", action="store_true", help="add 0x20: LV at half size")
                sub.add_argument("--jpeg", action="store_true", help="add 0x40: LV hardware JPEG compressed")
                sa = sub.parse_args(a.args)
                bench_feed(cam, sa.seconds, sa.flags | (LV_JPEG if sa.jpeg else 0) | (LV_HALF if sa.half else 0))

            elif a.cmd == "remote":
                on = 1 if a.args[:1] == ["on"] else 0
                cam.call("SetPentaxVendorMode", (0xD, 78380, on, 0, 0))   # P1 0xD, P2 the KP's model id (docs/usb-live.md)
                if not on and cam.has_kphb():   # vendor off leaves GUI mode 0 (no screen, dead keys) until this
                    cam.kphb_cmd(["shell camctl_setcammode 0"])
                di = parse_device_info(cam.call("GetDeviceInfo")[1])
                print(f"remote {'on' if on else 'off'}; ops:", " ".join(f"{o:04x}" for o in di["ops"]))

            elif a.cmd == "exposure":
                e = read_exposure(cam)
                print("  ".join(f"{k} {'—' if v is None else v}" for k, v in e.items()))

            elif a.cmd == "condition":
                sub = argparse.ArgumentParser(prog="kp usb condition")
                sub.add_argument("-o", "--out", type=Path)
                sa = sub.parse_args(a.args)
                _, data = cam.call("GetAllCondition")
                if sa.out:
                    sa.out.write_bytes(data)
                    print(f"GetAllCondition: {len(data)} bytes -> {sa.out}")
                else:
                    print(f"GetAllCondition: {len(data)} bytes")
                    print(hexdump(data[:256], 0))

            elif a.cmd == "shoot":
                if "--tether" in a.args:
                    cam.call("InitiatePentaxCapture", (1, 0), timeout=30_000)
                    print("InitiatePentaxCapture ok")
                elif cam.has_kphb():
                    print(cam.kphb_cmd(["hold sws", "sleep 400", "press swr 150", "release sws"]).rstrip())
                else:
                    raise PtpError("use --tether (after remote on) or start AGENT.KPHB")

            elif a.cmd == "focus":
                if not a.args:
                    raise PtpError("usage: kp usb focus STEPS (signed int; positive=far, negative=near)")
                steps = int(a.args[0])
                if not steps:
                    raise PtpError("focus: STEPS must not be 0 (the camera answers 0x201D); needs `remote on` first (else 0x2017)")
                direction = 1 if steps >= 0 else 0
                cam.call("FocusControl", (abs(steps), direction))
                print(f"FocusControl steps={abs(steps)} dir={direction} ok")

    except PtpError as e:
        sys.exit(f"kp usb: {e}")
    except Exception as e:
        if "Access denied" in str(e) or "Errno 13" in str(e):
            sys.exit("kp usb: no access to USB device; check udev rule or run `gio mount -u gphoto2://...`")
        if "Resource busy" in str(e) or "Errno 16" in str(e):
            sys.exit("kp usb: device busy (gvfsd-gphoto2?); run `gio mount -u gphoto2://...` and retry")
        raise


if __name__ == "__main__":
    main()
