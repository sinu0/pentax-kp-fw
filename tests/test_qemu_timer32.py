"""QEMU: the reload timers (qemu/hw/misc/kp-timer32.c) seen by a small guest program instead of the firmware: a periodic
timer (1 ms) underflows, raises its GIC line (IRQ 134) and, after UF is cleared, lowers it and underflows again; a one-shot
(timer 8, 10 us, no INTE) underflows once, with TMR 0 and no interrupt. The old Python model's busy-wait parking has no
QEMU counterpart (a spinning core just spins). Skips without a QEMU build.

The program runs on core 0 (polling, interrupts masked) and stores what it reads at 0x40310000; the GIC's ISPENDR4 shows the
timers' lines (bit 6 = IRQ 134, bit 8 = IRQ 136). Assembled with llvm-mc and ld.lld -Ttext=0x40300000:
    start: GICD_CTLR = 1, IRQs 134 and 136 enabled; timer 6 (0x2C011060) TMRLR 26999, TMCSR 0x1B; read TMR twice; wait for UF (poll TMCSR bit 2); store TMCSR, ISPENDR4;
    TMCSR = 0x1A (clear UF); store both; wait for UF again; store both; timer 8 (0x2C011080) TMRLR 269, TMCSR 3;
    wait for UF; store TMCSR, TMR, ISPENDR4; TMCSR = 2 (clear UF), delay, store TMCSR, TMR; flag = 1."""
import struct
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import AUDIO, QEMU, Qmp, spawn  # noqa: E402

PROGRAM = [
    0xee100fb0, 0xe2100003, 0x1a000037, 0xe59f10fc, 0xe59f20fc, 0xe59f40fc, 0xe3a03001, 0xe5823000,
    0xe3a03d05, 0xe5823110, 0xe3065977, 0xe5815008, 0xe3a0301b, 0xe5813000, 0xe5916004, 0xe5846000,
    0xe5916004, 0xe5846004, 0xeb000029, 0xe5916000, 0xe5846008, 0xe5926210, 0xe584600c, 0xe3a0301a,
    0xe5813000, 0xe5916000, 0xe5846010, 0xe5926210, 0xe5846014, 0xeb00001e, 0xe5916000, 0xe5846018,
    0xe5926210, 0xe584601c, 0xe3a03000, 0xe5813000, 0xe59f1084, 0xe300510d, 0xe5815008, 0xe3a03003,
    0xe5813000, 0xeb000012, 0xe5916000, 0xe5846020, 0xe5916004, 0xe5846024, 0xe5926210, 0xe5846028,
    0xe3a03002, 0xe5813000, 0xe3a08602, 0xe2588001, 0x1afffffd, 0xe5916000, 0xe584602c, 0xe5916004,
    0xe5846030, 0xe3a03001, 0xe5843034, 0xe320f003, 0xeafffffd, 0xe3a08301, 0xe5919000, 0xe3190004,
    0x112fff1e, 0xe2588001, 0x1afffffa, 0xe12fff1e, 0x2c011060, 0xf8101000, 0x40310000, 0x2c011080,
]
OUT = 0x40310000
NAMES = "tmr0 tmr1 st1 pend1 st_clr pend_clr st2 pend2 st_os tmr_os pend_os st_os2 tmr_os2 flag".split()


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with tempfile.TemporaryDirectory() as tmp:
        image, sock = Path(tmp) / "main.bin", Path(tmp) / "qmp"
        image.write_bytes(bytes(0x300000) + struct.pack(f"<{len(PROGRAM)}I", *PROGRAM))
        proc = spawn([str(QEMU), "-M", "kp", "-kernel", str(image), "-display", "none", "-monitor", "none", *AUDIO,
                      "-serial", "null", "-S", "-qmp", f"unix:{sock},server=on,wait=off", "-accel", "tcg,thread=multi"])
        try:
            qmp = Qmp(sock)
            qmp.call("cont")
            end = time.monotonic() + 20
            while True:
                words = [int(x, 16) for ln in qmp.hmp(f"xp /{len(NAMES)}wx {OUT:#x}").splitlines() for x in ln.split(":")[1].split()]
                if words[-1] or time.monotonic() > end:
                    break
                time.sleep(0.1)
        finally:
            proc.kill()
            proc.wait()
    r = dict(zip(NAMES, words))
    assert r["flag"] == 1, r
    assert 0 < r["tmr1"] < r["tmr0"] <= 26999, r                         # counts down from the reload value
    assert r["st1"] & 4 and r["pend1"] >> 6 & 1, r                       # periodic: UF and the IRQ line
    assert not r["st_clr"] & 4 and not r["pend_clr"] >> 6 & 1, r         # clearing UF lowers the line
    assert r["st2"] & 4 and r["pend2"] >> 6 & 1, r                       # and it underflows again
    assert r["st_os"] & 4 and r["tmr_os"] == 0 and not r["pend_os"] >> 8 & 1, r   # one-shot: UF, TMR 0, no interrupt (INTE off)
    assert not r["st_os2"] & 4 and r["tmr_os2"] == 0, r                  # and UF does not come again
    print("ok", r) if "-v" in sys.argv else print("ok")


if __name__ == "__main__":
    main()
