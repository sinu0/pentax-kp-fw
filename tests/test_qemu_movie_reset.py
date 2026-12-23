"""A power cycle stops the movie engines (qtest): the image analysis engine (kp-stub-ahip.c), the H.264 codec and its image
macros (kp-stub-h264.c) forget their enables and pending interrupts, as the rest of the machine does on a reset. Without
it an engine that ran at power-off interrupts the next boot before its driver exists."""
import json
import socket
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, spawn  # noqa: E402

AHIP, CODEC, MACRO = 0x24140000, 0xD0010000, 0x2002A100
SET = {AHIP + 0x410: 0x1E0200, AHIP + 0x100: 1, CODEC + 0x44: 0x800, 0xD0020000: 0x10000, MACRO + 0x100: 0x10001, MACRO: 1}
PENDING = (AHIP + 0x418, MACRO + 0x200)


def main():
    if not QEMU.exists():
        print("skip")
        return
    with tempfile.TemporaryDirectory(prefix="kp-") as td:
        path = f"{td}/qmp"
        p = spawn([str(QEMU), "-M", "kp", "-accel", "qtest", "-qtest", "stdio", "-display", "none", "-serial", "none",
                   "-monitor", "none", "-qmp", f"unix:{path},server=on,wait=off"],
                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

        def cmd(line):
            p.stdin.write(line + "\n")
            p.stdin.flush()
            r = p.stdout.readline().split()
            assert r and r[0] == "OK", (line, r)
            return int(r[1], 16) if len(r) > 1 else None

        try:
            for a, v in SET.items():
                cmd(f"writel {a:#x} {v:#x}")
            cmd("clock_step 20000000")
            assert all(cmd(f"readl {a:#x}") for a in PENDING), "the engines run and have something to report"
            with socket.socket(socket.AF_UNIX) as s:
                s.connect(path)
                f = s.makefile("rw")
                for c in ("qmp_capabilities", "system_reset"):
                    f.write(json.dumps({"execute": c}) + "\n")
                    f.flush()
                while '"RESET"' not in f.readline():
                    pass
            cmd("clock_step 20000000")
            left = {hex(a): v for a in (*SET, *PENDING) if (v := cmd(f"readl {a:#x}"))}
            assert not left, f"still set after the reset: {left}"
            assert cmd(f"readl {AHIP + 0x40C:#x}") == 0x221, "the engine still has its version"
        finally:
            p.kill()
    print("qemu movie reset ok: codec, image macros and AHIP are idle after a power cycle")


if __name__ == "__main__":
    main()
