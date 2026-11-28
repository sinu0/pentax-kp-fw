"""kp-usio debug UART (channel 5) through qtest: a written byte shows busy (TDRE clear) to the first status read,
even when its character time has already passed. The firmware's UART output (0x40300ec8) waits for TDRE to drop after
each byte; under MTTCG a slow host let the timer run first and the guest spun there forever (docs/af-loop-model.md 4.1,
the `camctl_drivefocus` hang under `--emu`).
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, spawn  # noqa: E402

SSR, TDR = 0x2C090053, 0x2C090054
READY = 0x03   # TDRE | TBI


def main():
    if not QEMU.exists():
        print("skip")
        return
    p = spawn([str(QEMU), "-M", "kp", "-accel", "qtest", "-qtest", "stdio", "-display", "none",
               "-serial", "none", "-monitor", "none"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

    def cmd(line):
        p.stdin.write(line + "\n")
        p.stdin.flush()
        r = p.stdout.readline().split()
        assert r and r[0] == "OK", (line, r)
        return int(r[1], 16) if len(r) > 1 else None

    try:
        assert cmd(f"readb {SSR:#x}") & READY == READY, "idle transmitter"
        for step_ns in (0, 1_000_000):   # status read right away, and after the timer has run (a slow host)
            cmd(f"writeb {TDR:#x} 0x41")
            if step_ns:
                cmd(f"clock_step {step_ns}")
            assert cmd(f"readb {SSR:#x}") & READY == 0, f"busy on the first read after a write (step {step_ns} ns)"
            assert cmd(f"readb {SSR:#x}") & READY == READY, "ready on the next read"
    finally:
        p.stdin.close()
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
    print("qemu usio ok: a written byte shows busy to one status read, also after its character time")


if __name__ == "__main__":
    main()
