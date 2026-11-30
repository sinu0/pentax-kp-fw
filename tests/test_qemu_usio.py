"""kp-usio debug UART (channel 5) through qtest: a written byte shows busy (TDRE clear) to the first status read,
even when its character time has already passed. The firmware's UART output (0x40300ec8) waits for TDRE to drop after
each byte; under MTTCG a slow host let the timer run first and the guest spun there forever (docs/af-loop-model.md 4.1,
the `camctl_drivefocus` hang under `--emu`).
Channel 1 in CSIO mode has the CC's port chip as its slave (kp_keys_port_chip): a transfer is an address byte, then
one byte per register from there up; ch0 has no slave and clocks in 0.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, spawn  # noqa: E402

SSR, TDR = 0x2C090053, 0x2C090054
READY = 0x03   # TDRE | TBI
SMR1, DR1, DR0, SMR0 = 0x2C090010, 0x2C090014, 0x2C090004, 0x2C090000
CSIO = 0x45    # SMR as DpuDriver sets it up: mode 2, BDS, SOE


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

        def frame(smr, dr, out):   # one transfer: set the mode up, send the bytes, collect what came back
            cmd(f"writeb {smr:#x} {CSIO:#x}")
            got = []
            for b in out:
                cmd(f"writeb {dr:#x} {b:#x}")
                got.append(cmd(f"readb {dr:#x}"))
            return got

        # port 25 (lens contacts, no lens 0x17), then 26 (not modelled, 0); port 1 (switch levels, none pressed)
        assert frame(SMR1, DR1, [0x19, 0, 0]) == [0, 0x17, 0], "port chip read with auto-increment"
        assert frame(SMR1, DR1, [0x01, 0]) == [0, 0xFF], "port chip switch port"
        assert frame(SMR0, DR0, [0x19, 0]) == [0, 0], "no slave on ch0"
    finally:
        p.stdin.close()
        try:
            p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
    print("qemu usio ok: a written byte shows busy to one status read, also after its character time; "
          "the port chip answers on ch1")


if __name__ == "__main__":
    main()
