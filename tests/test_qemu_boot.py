"""Q1: the QEMU `kp` machine boots main.bin and prints the Python emulator's first UART lines (skips without a QEMU build).

The Python run is the reference. QEMU gets as far as the NAND power-up (a stub in the Python emulator, docs/qemu-plan.md
Q1), so only the lines before that are compared: same text and order, tick numbers and ANSI colours ignored.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
QEMU = ROOT / "ext/qemu/build/qemu-system-arm"
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]
COMPARE = 2  # UART lines both runs must agree on


def normal(line):
    line = re.sub(r"\x1b\[[0-9;]*m", "", line)
    line = re.sub(r"^(uart: )?(\s*->)?", "", line)
    return re.sub(r"\[CT\] \d+", "[CT] N", line).strip()


def uart_lines(argv, only=None):
    out = subprocess.run(argv, capture_output=True, text=True, timeout=120).stdout
    lines = [normal(l.split("uart: ", 1)[1] if only else re.sub(r"^\s*[\d.]+\s+", "", l)) for l in out.splitlines() if not only or "uart: " in l]
    return [l for l in lines if l]


def main():
    if not QEMU.exists():
        print("skip")
        return
    ref = uart_lines([*KPEMU, "soc", "run", "--cores", "2", "--ms", "1500", "--set", "uart=-"], only=True)[:COMPARE]
    for mode in ([], ["--single"]):
        got = uart_lines([*KPEMU, "qemu", "run", "--ms", "4000", "--until", r"CCMain.*Accelerometer", *mode])
        assert got[:COMPARE] == ref, (mode, got[:5], ref)
    print("ok")


if __name__ == "__main__":
    main()
