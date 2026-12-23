"""Runtime mods switched while the camera runs (QEMU), through the agent's `mod` command, which is what Studio and
`./kp e2e mods` use; the menu's Mods tab calls the same function of the patcher (kphb_mods.h, tests/test_qemu_launcher.py).
What RAM holds is compared with the firmware image in guest memory (pmemsave), not with what the camera says:

- a boot without MODS.INI: `mod` loads the patcher; every mod of tools/mods_patches.json on, off, on again, off: exactly
  its words change and come back; a mod that is read at start only (usb_normal, debug_banner) says "restart" and
  changes nothing; a new value for a mod that is on; a bad value and an unknown mod are errors.
- a word that holds something else: switching on, and switching off, changes nothing and says so.
- all mods on: live view programs the zebra thresholds, a picture is taken; zebra_high off: the next live view has the
  stock threshold; `mod off`: the image is stock again.
- a fault after a live switch: CRASH.TXT lists the mods that are on now, and leaves the boot mark.
- `mod save`, then the next boot (a safe one, after that fault): nothing in RAM, state "restart", a mod still goes on
  live; the boot after it: the saved mods are on. `mod off` there takes the patch32= line back too, and the crash
  record then names no mod for the word it had changed.

QEMU has no I-cache: that the KP runs a changed instruction at once is for the camera (docs/mods.md "Live switching").
Run: .venv/bin/python -I tests/test_qemu_mods_live.py. Skips without a QEMU build."""
import re
import struct
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb, mods_ini  # noqa: E402

BASE, SIZE = 0x40000000, 0x1000000      # the firmware's code and tables
CC_RAM = range(0x40200000, 0x40300000)  # the CC core's variables, inside the image range
YWTH_LCD = 0x200C4310                   # LCD luminance alarm: low << 24, high << 8 (tests/test_qemu_mods.py)
FW_PC = 0x406ED150                      # the word `crashtest fw` faults in
BOOT_ONLY = {"usb_normal", "debug_banner"}
UNKNOWN = {"afc_sensitivity", "astrotracer_speed_pct", "crop_43_mode"}


class Kp:
    def __init__(self, q, cam, tmp):
        self.q, self.cam, self.dump = q, cam, tmp / "ram.bin"

    def image(self):
        """The firmware image in guest memory, the CC core's variables blanked."""
        self.q.qmp.hmp(f'pmemsave {BASE:#x} {SIZE:#x} "{self.dump}"')
        b = bytearray(self.dump.read_bytes())
        b[CC_RAM.start - BASE:CC_RAM.stop - BASE] = bytes(len(CC_RAM))
        return bytes(b)

    def mod(self, args="", err=None):
        """{key: state...} after `mod ARGS`; with `err` the command must fail with that text."""
        out = self.cam.kphb_cmd([f"mod {args}".strip()])
        assert out.startswith("mod err" if err else "mod ok") and (err or "") in out, f"mod {args}: {out[:300]}"
        return mods_ini.states(out)

    def poke(self, va, val):
        assert " ok 0x" in self.cam.kphb_cmd([f"poke32 {va:#x} {val:#x}"]), hex(va)

    def live_view(self):
        """Enter live view, the LCD alarm register there, leave."""
        q, at = self.q, len(self.q.log)
        q.hold("live")
        assert q.wait(r"New Mode Id 3$", 20_000, at), q.text()[-1500:]
        q.run(1500)
        ywth = int(q.qmp.hmp(f"xp /1wx {YWTH_LCD:#x}").split(":")[1], 16)
        q.hold("live", False)
        assert q.wait(r"New Mode Id 1$", 8000, at), q.text()[-1500:]
        q.run(800)
        return ywth

    def crash(self, sd, arg=""):
        """CRASH.TXT after `crashtest`, the blue screen closed."""
        q, at = self.q, len(self.q.log)
        assert "ok task" in self.cam.kphb_cmd([f"crashtest {arg}".strip()])
        assert q.wait(r"\[MENU\] showing a caught crash", 8000, at), q.text()[-2000:]
        q.run(500)
        q.press("menu", 200)
        assert q.wait(r"\[MENU\] close", 3000, at), q.text()[-1500:]
        q.run(800)
        return (sd / "KPHB/CRASH.TXT").read_text()


def with_words(image, patches):
    b = bytearray(image)
    for tag, va, size, old, new in patches:
        at = va - BASE
        assert int.from_bytes(b[at:at + size], "little") == old, f"{tag} @{va:#x}"
        b[at:at + size] = new.to_bytes(size, "little")
    return bytes(b)


def same(got, want, what):
    if got != want:
        bad = [i for i in range(0, SIZE, 4) if got[i:i + 4] != want[i:i + 4]]
        raise AssertionError(f"{what}: {len(bad)} words differ: " + ", ".join(
            f"{BASE + i:#x}={got[i:i + 4][::-1].hex()} not {want[i:i + 4][::-1].hex()}" for i in bad[:8]))


@contextmanager
def boot(tmp, root, sd, wait=None):
    sock = tmp / "hl.sock"
    sock.unlink(missing_ok=True)
    with Session(sdcard=sd, root=root, lens="kaf", mode="icount",
                 args=["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]) as q:
        if wait:
            assert q.wait(wait, 15_000), q.text()[-1500:]
        assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 60_000), q.text()[-1500:]
        q.run(1000)
        with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
            yield Kp(q, cam, tmp)


def each_mod(kp, mods, stock):
    for key, _, line, patches in mods:
        val = line.split("=", 1)[1]
        if key in BOOT_ONLY:
            for args, state in ((f"{key} {val}", "restart"), (f"{key} off", "off")):
                assert kp.mod(args)[key]["state"] == state, key
                same(kp.image(), stock, f"{key} ({state}) must change nothing")
            continue
        on = with_words(stock, patches)
        for args, state, want in ((f"{key} {val}", "on", on), (f"{key} off", "off", stock)) * 2:
            got = kp.mod(args)
            assert got[key]["state"] == state and sum(m["state"] != "off" for m in got.values()) == (state == "on"), got
            same(kp.image(), want, args)
        print(f"  ok  {key}: {len(patches)} words on, off, on, off", flush=True)

    kp.mod("zebra_high 235")
    assert kp.mod("zebra_high 240")["zebra_high"] == {"state": "on", "takes": "live", "want": True, "value": "240"}
    assert struct.unpack_from("<I", kp.image(), 0x4052255C - BASE)[0] == 0xE30020F0   # movw r2, #240
    kp.mod("zebra_high 999", err="no such mod or value")
    kp.mod("zebra 1", err="no such mod or value")
    assert kp.mod()["zebra_high"]["value"] == "240"
    kp.mod("zebra_high off")
    same(kp.image(), stock, "after a value change")


def refusals(kp, mods, stock):
    key, _, line, patches = next(m for m in mods if m[0] == "movie_af_speed")
    val, (_, va, _, old, new) = line.split("=", 1)[1], patches[-1]   # the last word: the ones before it must stay too
    kp.poke(va, 0x12345678)
    before = kp.image()
    assert kp.mod(f"{key} {val}", err=f"nothing changed: {va:#x} holds 0x12345678")[key]["state"] == "failed"
    same(kp.image(), before, "refused on")
    kp.poke(va, old)
    assert kp.mod(f"{key} {val}")[key]["state"] == "on"
    kp.poke(va, 0x12345678)
    before = kp.image()
    assert kp.mod(f"{key} off", err="nothing changed")[key]["state"] == "failed"
    same(kp.image(), before, "refused off")
    kp.poke(va, new)
    assert kp.mod(f"{key} off")[key]["state"] == "off"
    same(kp.image(), stock, "after the refusals")
    print("  ok  a changed word: neither on nor off touches RAM", flush=True)


def main():
    if not QEMU.exists():
        print(f"skip: needs {QEMU}")
        return
    mods = mods_ini.live()
    assert len(mods) == len(mods_ini.defaults()), "tools/mods_patches.json is stale"
    live = [m for m in mods if m[0] not in BOOT_ONLY]
    with tempfile.TemporaryDirectory(prefix="kp-modlive-") as td:
        tmp = Path(td)
        root, sd = kp_app.prepare("launcher", tmp)
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        ini = sd / "KPHB/MODS.INI"
        assert not ini.exists()
        with boot(tmp, root, sd) as kp:
            stock = kp.image()
            file = bytearray((root / "main.bin").read_bytes()[:SIZE])
            file[CC_RAM.start - BASE:CC_RAM.stop - BASE] = bytes(len(CC_RAM))
            same(stock, bytes(file), "a boot without mods runs the stock image")
            got = kp.mod()
            assert {k: m["takes"] for k, m in got.items()} == {
                k: "restart" if k in BOOT_ONLY else "unknown" if k in UNKNOWN else "live" for k, *_ in mods}, got
            assert all(m["state"] == "off" for m in got.values()) and not ini.exists(), got
            assert not (sd / "KPHB/BOOTING").exists(), "a patcher loaded late must not make the next boot a safe one"
            each_mod(kp, mods, stock)
            refusals(kp, mods, stock)

            want = stock
            for _, _, line, patches in live:
                kp.mod(line.replace("=", " "))
                want = with_words(want, patches)
            same(kp.image(), want, "all on")
            assert "setting ok" in kp.cam.kphb_cmd(["setting set 0x8e 1"]), "Highlight Alert on"
            ywth = kp.live_view()
            assert ywth == (16 << 8) << 16 | 235 << 8 | 0xFF, f"zebra on live: YWTH {ywth:#x}"
            kp.mod("zebra_high off")
            ywth = kp.live_view()
            assert ywth == (16 << 8) << 16 | 254 << 8 | 0xFF, f"zebra_high off live: YWTH {ywth:#x}"
            at = len(kp.q.log)
            kp.q.hold("sws"); kp.q.run(800); kp.q.hold("swr"); kp.q.run(300); kp.q.hold("swr", False); kp.q.hold("sws", False)
            assert kp.q.wait(r"New Mode Id 4$", 30_000, at), kp.q.text()[-1500:]
            kp.q.run(2500)
            assert all(m["state"] == "off" for m in kp.mod("off").values())
            same(kp.image(), stock, "all off")
            print("  ok  all on through live view (zebra thresholds follow) and a shot, `mod off`: stock image", flush=True)

            kp.mod("zebra_low 16")
            kp.mod("lv_af_speed 9000")
            txt = kp.crash(sd)
            assert "mods on: zebra_low, lv_af_speed\n" in txt, txt
            assert (sd / "KPHB/BOOTING").exists(), "a caught fault leaves the boot mark"
            kp.mod("zebra_low off")
            kp.mod("zebra_high 240")
            kp.mod("save")
        assert len(list(sd.rglob("*.JPG"))) == 1
        lines = ini.read_text().splitlines()
        assert [x for x in lines if x[0] != "#"] == ["zebra_high=240", "lv_af_speed=9000"] and "#zebra_low=16" in lines, lines
        print("  ok  CRASH.TXT lists the mods on at that moment; MODS.INI saved", flush=True)

        old = struct.unpack_from("<I", stock, FW_PC - BASE)[0]
        ini.write_text(ini.read_text() + f"; mine\r\npatch32={FW_PC:#x},{old:#x},{old:#x}\r\npatch16=0x40AAA740,999,998\r\n")
        with boot(tmp, root, sd, r"\[PATCHER\] SAFE MODE") as kp:
            got = kp.mod()
            assert {k for k, m in got.items() if m["state"] == "restart"} == {"zebra_high", "lv_af_speed", "patch32"}, got
            assert struct.unpack_from("<I", kp.image(), 0x4052255C - BASE)[0] == 0xE5D02000, "a mod in RAM in safe mode"
            assert kp.mod("zebra_high 240")["zebra_high"]["state"] == "on"
            assert struct.unpack_from("<I", kp.image(), 0x4052255C - BASE)[0] == 0xE30020F0
        print("  ok  safe boot: nothing applied, a mod still goes on live", flush=True)

        with boot(tmp, root, sd, r"\[PATCHER\] done: ok=5 err=0") as kp:
            got = kp.mod()
            assert {k: m["value"] for k, m in got.items() if m["state"] == "on"} == {
                "zebra_high": "240", "lv_af_speed": "9000", "patch32": ""}, got
            txt = kp.crash(sd, "fw")
            assert "mods on: zebra_high, lv_af_speed, patch32\n" in txt and "patched by mod patch32" in txt, txt
            got = kp.mod("off")
            assert all(m["state"] == "off" for m in got.values()) and "patch32" not in got, got
            same(kp.image(), stock, "all off after a boot with mods")
            txt = kp.crash(sd, "fw")
            assert re.search(r"mods: none\n", txt) and "patched by mod" not in txt, txt
            kp.mod("save")
        lines = ini.read_text().splitlines()
        assert all(x[0] in "#;" for x in lines) and "; mine" in lines and "#patch16=0x40AAA740,999,998" in lines, lines
        print("  ok  the boot after it has the saved mods; `mod off` + save: stock image, record and MODS.INI", flush=True)
    print(f"qemu mods live ok: {len(live)} mods on and off live against the guest's memory, {len(BOOT_ONLY)} wait for a restart")


if __name__ == "__main__":
    main()
