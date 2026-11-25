"""Q2/Q3: the KP display and key devices on their own, `-M kp-devtest` + qtest (skips without a QEMU build).

Display: a layer setup is written into the display registers and RAM through qtest and the QMP screendump is
compared with emu/soc/frame.py's picture for the same registers and RAM. Keys: every key set through `qom-set`
changes the bytes the CC reads (matrix, chip ports, the SWITCH register, GPIO pins) as emu/soc/devices/cc_keys.py says.
"""
import binascii
import os
import random
import socket
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))   # the test is run with -I

from emu.soc import frame                                # noqa: E402
from emu.soc.devices import cc_keys                      # noqa: E402
from emu.soc.stubs.rx113 import SWITCH_BUTTONS           # noqa: E402
from emu.targets.qemu import Qmp                         # noqa: E402

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
DISP, LCD, RAM = 0x200C0000, 1 << 14, 0x40000000
GPIO, SWITCH = 0xD0002000, 0xD0004008
P0, PD = 0x00, 0x34
VSYNC_NS = 16666667


class Qtest:
    def __init__(self, conn):
        self.f = conn.makefile("rw")

    def cmd(self, line):
        self.f.write(line + "\n")
        self.f.flush()
        reply = self.f.readline().split()
        assert reply and reply[0] == "OK", (line[:60], reply)
        return reply[1:]

    def writel(self, addr, val):
        self.cmd(f"writel {addr:#x} {val:#x}")

    def readl(self, addr):
        return int(self.cmd(f"readl {addr:#x}")[0], 16)

    def write(self, addr, data):
        self.cmd(f"write {addr:#x} {len(data):#x} 0x{data.hex()}")

    def step(self, ns):
        self.cmd(f"clock_step {ns}")


class Machine:
    def __enter__(self):
        self.tmp = tempfile.TemporaryDirectory()
        tmp = Path(self.tmp.name)
        srv = socket.socket(socket.AF_UNIX)
        srv.bind(str(tmp / "qtest"))
        srv.listen(1)
        self.proc = subprocess.Popen(
            [str(QEMU), "-M", "kp-devtest", "-accel", "qtest", "-qtest", f"unix:{tmp / 'qtest'}", "-display", "none",
             "-monitor", "none", "-serial", "none", "-qmp", f"unix:{tmp / 'qmp'},server=on,wait=off"])
        self.qtest = Qtest(srv.accept()[0])
        self.qmp = Qmp(tmp / "qmp")
        self.dir = tmp
        return self

    def __exit__(self, *exc):
        self.proc.kill()
        self.proc.wait()
        self.tmp.cleanup()

    def prop(self, name, value=None):
        if value is None:
            return self.qmp.call("qom-get", path="/machine/kp-keys", property=name)
        reply = self.qmp.call("qom-set", path="/machine/kp-keys", property=name, value=value)
        assert reply == {}, reply

    def screendump(self):
        """(width, height, RGB bytes) of the console."""
        path = self.dir / "shot.ppm"
        reply = self.qmp.call("screendump", filename=str(path), format="ppm")
        assert reply == {}, reply
        head, data = path.read_bytes().split(b"\n255\n", 1)
        magic, size = head.split(b"\n", 1)
        width, height = map(int, size.split())
        assert magic == b"P6" and len(data) == 3 * width * height
        return width, height, data


def rgb(rgba):
    out = bytearray(rgba)
    del out[3::4]
    return bytes(out)


def check_frame(m, regs, ram, vsyncs=0):
    """Write `regs` (offsets from the display base) and `ram` to the machine; its picture must be frame.py's."""
    m.qtest.write(RAM, bytes(ram))
    for off, val in regs.items():
        m.qtest.writel(DISP + off, val)

    class Regs:
        def __init__(self):
            self.vsyncs = [0, vsyncs]

        def r(self, off):   # the same trigger read-back as the device: written 1 reads 3
            val = regs.get(off & ~3, 0)
            return val & ~3 | 3 if off & 0xFFF == frame.TRG and val & 3 == 1 else val

    fake = Regs()
    width, height, pixels, _ = frame.render(fake, lambda addr, n: bytes(ram[addr - RAM:addr - RAM + n]))
    got = m.screendump()
    assert got[:2] == (width, height), (got[:2], (width, height))
    assert got[2] == rgb(pixels), "picture differs from frame.py"
    return got


def display_test(m):
    rnd = random.Random(7)
    ram = bytearray(rnd.randbytes(0x100000))
    L = LCD
    ya, ca, o0, o1 = RAM + 0x1000, RAM + 0x20000, RAM + 0x40000, RAM + 0x80000
    for base, w, h, pitch, alphas in ((o0 - RAM, 80, 40, 384, (0, 255, 90)), (o1 - RAM, 50, 30, 200, (255, 128, 0, 33))):
        for row in range(h):   # a mix of transparent, opaque and half transparent pixels
            for x in range(w):
                ram[base + row * pitch + 4 * x + 3] = rnd.choice(alphas)
    regs = {
        L | frame.OUT | frame.TRG: 1,
        L | frame.MAIN | frame.TRG: 1, L | frame.MAIN | frame.IDT: 4, L | frame.MAIN | frame.M_ISIZE: 64 << 16 | 96,
        L | frame.MAIN | frame.M_YSA0: ya, L | frame.MAIN | frame.M_YHGA: 128,
        L | frame.MAIN | frame.M_CSA0: ca, L | frame.MAIN | frame.M_CHGA: 128,
        L | frame.OSD0 | frame.TRG: 1, L | frame.OSD0 | frame.O_AREN: 1, L | frame.OSD0 | frame.O_ISIZE0: 40 << 16 | 80,
        L | frame.OSD0 | frame.O_SA0: o0, L | frame.OSD0 | frame.O_HGA0: 384,
        L | frame.OSD0 | frame.O_TDSTA: 2 << 16 | 4, L | frame.OSD0 | frame.O_DSTA0: 6 << 16 | 6,
        L | frame.OSD1 | frame.TRG: 1, L | frame.OSD1 | frame.O_AREN: 1, L | frame.OSD1 | frame.O_ISIZE0: 30 << 16 | 50,
        L | frame.OSD1 | frame.O_SA0: o1, L | frame.OSD1 | frame.O_HGA0: 200, L | frame.OSD1 | frame.O_DSTA0: 20 << 16 | 40,
    }
    # a stopped output is black at the GUI's size, FDOEN shows the forced colour
    m.qtest.writel(DISP + L + frame.OUT + frame.TRG, 0)
    assert m.screendump() == (720, 480, bytes(3 * 720 * 480))
    m.qtest.writel(DISP + L + frame.OUT + frame.TRG, 1)
    assert m.qtest.readl(DISP + L + frame.OUT + frame.TRG) == 3
    check_frame(m, {**regs, L | frame.OUT | frame.FDOEN: 1, L | frame.OUT | frame.FODATA: 0x808000}, ram)
    check_frame(m, {**regs, L | frame.OUT | frame.FDOEN: 0}, ram)                       # main + 2 OSDs
    regs[L | frame.OSD0 | frame.O_AREN] = 0
    check_frame(m, regs, ram)                                                            # OSD 0 off
    regs[L | frame.OSD0 | frame.O_AREN] = 1
    # luminance alarm: bright luma white-ish, dark luma blue-ish; blinks 2 frames on, 2 off
    regs.update({L | frame.MAIN | frame.YWTH: 20 << 8 << 16 | 200 << 8 | 0xFF,
                 L | frame.MAIN | frame.YWHS0: 0xE0 << 24 | 1, L | frame.MAIN | frame.YWHS1: 0x90 << 24 | 0x60 << 8,
                 L | frame.MAIN | frame.YWLS0: 0x40 << 24 | 1, L | frame.MAIN | frame.YWLS1: 0x20 << 24 | 0xB0 << 8,
                 L | frame.MAIN | frame.YWBLINK: 1 << 8 | 1})
    check_frame(m, regs, ram)
    # the vsync flag comes with the clock; two vsyncs put the blink into its "off" half
    assert m.qtest.readl(DISP + L + frame.OUT + 0x114) == 0
    m.qtest.writel(DISP + L + frame.OUT + 0x110, 1 << 16)
    m.qtest.step(2 * VSYNC_NS + 1000)
    assert m.qtest.readl(DISP + L + frame.OUT + 0x114) == 1 << 16
    check_frame(m, regs, ram, vsyncs=2)
    m.qtest.writel(DISP + L + frame.OUT + 0x114, 1 << 16)    # write 1 to clear
    assert m.qtest.readl(DISP + L + frame.OUT + 0x114) == 0
    # a screendump as PNG too
    path = m.dir / "shot.png"
    assert m.qmp.call("screendump", filename=str(path), format="png") == {}
    assert path.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n"


def key_test(m):
    names = m.prop("key-names").split(",")
    assert set(names) == set(cc_keys.KEYS) | set(SWITCH_BUTTONS), names
    assert m.prop("dial") == cc_keys.DIAL["P"] and m.prop("sfd") == 7
    rest = {"row": [0xFF, 0xFF, 0xFF, cc_keys.DIAL["P"] << 4 | cc_keys.SD_CODES[0]], "port": {1: 0xFF, 25: 0x17},
            "wake": 0x0E, "gpio": {P0: 0xBF, PD: 0xFF}}  # `main` is down from the start; kp-gpio idles P0 bit 6 (SRIC busy) low
    rest["row"][2] = 0xFF

    def expect(down):   # what cc_keys.py would give with these keys pressed
        row, port, wake, gpio = list(rest["row"]), dict(rest["port"]), rest["wake"] | 1, dict(rest["gpio"])
        for name in down:
            if name in cc_keys.KEYS:
                source, index, mask = cc_keys.KEYS[name]
                if source == "row":
                    row[index] &= ~mask
                elif source == "port":
                    port[index] &= ~mask
                elif source == "wake":
                    wake &= ~mask
                else:
                    gpio[index] &= ~mask
        return row, port, wake & 0x0F, gpio

    def read_all():
        matrix, ports = m.prop("matrix"), m.prop("ports")
        mmio = m.qtest.readl(SWITCH)
        assert mmio == m.prop("wake")
        return ([matrix >> 8 * i & 0xFF for i in range(4)], {1: ports & 0xFF, 25: ports >> 8}, mmio,
                {P0: m.qtest.readl(GPIO + P0) & 0xFF, PD: m.qtest.readl(GPIO + PD) & 0xFF})

    # the states without main: the reference's initial state has main on (bit 0 of the wake byte low)
    assert read_all()[2] == 0x0E
    for name in names:
        bit = 1 << names.index(name)
        if name == "main":
            continue
        m.prop("keys", bit | 1 << names.index("main"))
        got, want = read_all(), expect({name, "main"})
        assert got == want, (name, got, want)
    m.prop("keys", 1 << names.index("main"))
    assert read_all() == expect({"main"})
    m.prop("keys", 0)
    assert m.qtest.readl(SWITCH) == 0x0F   # main switch off: bit 0 high
    m.prop("keys", 1 << names.index("main"))
    # dials, lens, e-dials
    m.prop("dial", cc_keys.DIAL["Av"])
    m.prop("sfd", 3)
    assert m.prop("matrix") >> 24 == cc_keys.DIAL["Av"] << 4 | cc_keys.SD_CODES[0]
    assert m.prop("matrix") >> 16 & 0xFF == 0xF8 | 3
    m.prop("turn-sd", 1)
    assert m.prop("matrix") >> 24 & 0x0F == cc_keys.SD_CODES[-1]   # the index goes down for positive clicks
    m.prop("turn-sd", -1)
    assert m.prop("matrix") >> 24 & 0x0F == cc_keys.SD_CODES[0]
    m.prop("turn-fd", 3)
    m.prop("turn-fd", -1)
    m.prop("turn-rd", -200)
    assert (m.prop("turn-fd"), m.prop("turn-rd")) == (2, -200)
    m.prop("lens", "kaf")
    assert m.prop("ports") >> 8 == cc_keys.LENS_MODES["kaf"] and m.prop("lens") == "kaf"
    for name, value in (("dial", 0), ("dial", 4), ("sfd", 8), ("lens", "zoom"), ("keys", 1 << 40), ("matrix", 1)):
        reply = m.qmp.call("qom-set", path="/machine/kp-keys", property=name, value=value)
        assert isinstance(reply, dict) and "class" in reply, (name, value, reply)
    # keyboard: m = MENU, held for the CC's scans even when tapped
    def key(qcode, down):
        event = {"type": "key", "data": {"down": down, "key": {"type": "qcode", "data": qcode}}}
        assert m.qmp.call("input-send-event", events=[event]) == {}
    menu = 1 << names.index("menu")
    key("m", True)
    assert m.prop("keys") & menu and m.prop("matrix") & 4 == 0
    key("m", False)
    assert m.prop("keys") & menu, "released before the minimum hold"
    m.qtest.step(130_000_000)
    assert not m.prop("keys") & menu and m.prop("matrix") & 4
    key("shift", True)
    key("ret", True)
    both = 1 << names.index("sws") | 1 << names.index("swr")
    assert m.prop("keys") & both == both
    key("ret", False)
    key("shift", False)
    m.qtest.step(400_000_000)
    assert not m.prop("keys") & both and m.qtest.readl(GPIO + P0) & 0x20


def main():
    if not QEMU.exists() or b"kp-devtest" not in subprocess.run([str(QEMU), "-M", "help"], capture_output=True).stdout:
        print("skip")
        return
    with Machine() as m:
        display_test(m)
    with Machine() as m:
        key_test(m)
    print("ok")


if __name__ == "__main__":
    main()
