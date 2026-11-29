"""Viewfinder phase AF in AF.C on the QEMU `kp` machine (docs/af-loop-model.md "9. AF-C"): with lens=kaf, AF.C (setting 0xa0 = 2)
and a held half press, the firmware's own servo follows a moving subject (/machine/kp-af `target-speed`, pulses per second of
guest time) and holds focus through a jump for the AF hold time of setting 0xa9 (Hold AF Status: 0 Off, 1 Low, 2 Medium, 3 High
-> CoreCom 0x181 -> `SetHoldTime` 0, 400, 800, 1200 ms). The settings go in through the agent (hostlink) and reach the CC with
the control-panel push (INFO twice). Three checks, each a table:
  - small steps: the share of blocks the CC classifies as moving (docs/af.md "Block states", aflog `dyn` line) in the first
    cycles after a subject jump of 40..60 pulses: the motion threshold W + 15 decides where it flips;
  - ramps of +-1000 pulses/s: the lens follows, mean and max |target - pos| after the first 300 ms;
  - a jump of 600 pulses (427 defocus units, above the hold limit 346): the lens waits the hold time before it follows.
--poke ADDR:OLD:NEW (repeatable) writes a CC image word at run time (never main.bin; OLD is checked against the image) and
prints the tables without the stock assertions: the check of an AF-C mod (docs/handoff.md).
Run: .venv/bin/python -I tests/test_qemu_afc.py [--poke ...]. Skips without a QEMU build."""
import argparse
import os
import re
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402
from tools import kp_app, kp_usb  # noqa: E402

AF = "/machine/kp-af"
EV = re.compile(r"af: (\d+) ns (\w+) ?(.*)")
HOLD_TIME = 0x402005D8   # G_ALG+0x20 (u16, ms): SetHoldTime's result
HOLD_MS = {0: 0, 1: 400, 3: 1200}
SMALL = (40, 50, 55, 60)  # pulses; 1 pulse = 0.71 defocus units (K = 360)


def xp16(q, addr):
    return int(q.qmp.hmp(f"xp /1hx {addr:#x}").split(":")[1], 16)


def push(q, sock, level):
    """AF.C and the AF hold level into the DC's settings, then to the CC (control panel open and close)."""
    with kp_usb.Camera(kp_usb.SocketLink(sock)) as cam:
        out = cam.kphb_cmd(["setting set 0xa0 2", f"setting set 0xa9 {level}"])
        assert out.count("setting ok") == 2, out
    for _ in range(2):
        q.press("info", 150)
        q.run(1200)


def scenario(q, ms, step=0, speed=0):
    """Half press with the subject where the lens is, 500 ms to settle, then at t = 0 the subject jumps `step` pulses or
    starts moving at `speed` pulses/s; `ms` of samples. Returns (rows (t ms, target, pos) relative to the start, events
    (t ms, name, args), hold time field)."""
    pos0 = q.qom_get(AF, "pos")
    q.qom_set(AF, "target", pos0)
    q.run(30)
    q.qom_set(AF, "log", 1)
    n = len(q.log)
    q.hold("sws")
    q.run(500)
    q.qmp.call("stop")                         # the move at an exact guest time
    t0 = q.guest_ms()
    q.qom_set(AF, "target", q.qom_get(AF, "pos") + step)
    q.qom_set(AF, "target-speed", speed)
    q.qmp.call("cont")
    rows = []
    while q.guest_ms() - t0 < ms:
        q.run(10)
        rows.append((q.guest_ms() - t0, q.qom_get(AF, "target") - pos0, q.qom_get(AF, "pos") - pos0))
    q.qom_set(AF, "target-speed", 0)
    hold = xp16(q, HOLD_TIME)
    q.qom_set(AF, "log", 0)
    q.hold("sws", False)
    q.run(300)
    ev = [(int(m[1]) / 1e6 - t0, m[2], m[3]) for _, line in q.log[n:] if (m := EV.search(line))]
    return rows, ev, hold


def moving_share(ev):
    """Largest share of blocks in a moving state (1, 2) over the first two classification cycles after t = 0."""
    shares = []
    for t, name, a in ev:
        if name == "dyn" and t > 0:
            c = [int(x) for x in a.split()[:6]]
            shares.append((c[1] + c[2]) / max(sum(c), 1))
    return max(shares[:2], default=0)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--poke", action="append", default=[], help="ADDR:OLD:NEW, a CC image word (hex)")
    args = ap.parse_args()
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    image = (ROOT / "unpacked/main.bin").read_bytes()
    pokes = [tuple(int(x, 16) for x in p.split(":")) for p in args.poke]
    for addr, old, _ in pokes:
        assert struct.unpack_from("<I", image, addr - 0x40000000)[0] == old, f"{addr:#x} is not {old:#x} in main.bin"
    stock = not pokes
    os.environ["KP_AF_LOG"] = "0"
    with tempfile.TemporaryDirectory(prefix="kp-afc-") as td:
        root, sd = kp_app.prepare("launcher", Path(td))
        (sd / "KPHB/HOSTLINK.ON").write_text("test\r\n")
        sock = Path(td) / "hl.sock"
        link = ["-chardev", f"socket,id=hostlink,path={sock},server=on,wait=off"]
        with Session(sdcard=sd, root=root, mode="icount", lens="kaf", args=link) as q:
            assert q.wait(r"\[AGENT\] USB PTP session start.*order 0x19", 40_000), q.text()[-1500:]
            assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
            q.qom_set(AF, "range", 30000)        # no end stop within the ramps
            for addr, _, new in pokes:
                q.qom_set(AF, "poke", addr << 32 | new)
            push(q, sock, 1)

            print("small steps (subject jumps, lens in focus): share of blocks classified moving in the first cycles")
            share = {}
            for step in SMALL:
                share[step] = moving_share(scenario(q, 150, step=step)[1])
                print(f"  {step:+4d} pulses ({step * 256 / 360:4.1f} units): {share[step]:4.0%}")
            flip = next((s for s in SMALL if share[s] > 0.5), None)
            print(f"  smallest step with most blocks moving: {flip}")

            print("ramps (subject moves at a constant speed): |target - pos| in pulses after 300 ms")
            ramp = {}
            for speed in (1000, -1000):
                rows = scenario(q, 2000, speed=speed)[0]
                err = [tg - p for t, tg, p in rows if t >= 300]
                ramp[speed] = (sum(map(abs, err)) / len(err), max(map(abs, err)), sum(err) / len(err), rows[-1])
                print(f"  {speed:+5d}/s: mean {ramp[speed][0]:5.1f}, max {ramp[speed][1]:4d}, mean signed {ramp[speed][2]:+6.1f}, "
                      f"end target {rows[-1][1]:+5d} pos {rows[-1][2]:+5d}")

            print("AF hold (jump of +600 pulses): wait from the jump to the first drive")
            hold = {}
            for level in (1, 3, 0):
                if level != 1:
                    push(q, sock, level)
                rows, ev, field = scenario(q, 2900 if level == 3 else HOLD_MS[level] + 800, step=600)   # room for a 2000 ms High
                wait = next((t for t, name, a in ev if name == "drive_start" and t > 0), None)
                hold[level] = (field, wait, rows[-1][1] - rows[-1][2])
                print(f"  level {level}: hold time {field:4d} ms, first drive after {wait and round(wait, 1)} ms, "
                      f"end error {hold[level][2]:+d} pulses")

    if not stock:
        print("pokes applied: tables only, no stock assertions")
        return
    assert share[60] > 0.5 and share[40] < 0.1, f"motion classification: {share}"   # measured: 4 %, 4 %, 84 %, 100 %
    # Tolerances from this lens's windows (G_ALG, W = 8): mean within the in-focus window +0x28 = 83 units (117 pulses) with
    # margin, max within the AF range +0x22 = 332 units (467 pulses). Measured: mean 19..55, max 88..195 (the overshoot of
    # the moving-object drive and the firmware's 128-pulse correction after it).
    for speed, (mean, mx, _, end) in ramp.items():
        assert mean <= 80 and mx <= 250, f"ramp {speed}: mean {mean:.1f}, max {mx}"
        assert abs(end[2]) >= 1600, f"ramp {speed}: the lens did not follow, {end}"
    for level, (field, wait, end_err) in hold.items():
        assert field == HOLD_MS[level], f"level {level}: hold time field {field}"
        assert wait is not None and HOLD_MS[level] <= wait <= HOLD_MS[level] + 60, f"level {level}: first drive after {wait}"
        assert abs(end_err) <= 60, f"level {level}: lens {end_err:+d} pulses off after the hold"
    print("ok")


if __name__ == "__main__":
    main()
