"""Q1: the QEMU `kp` machine boots main.bin to `RootFactory is started` with the Python emulator's UART lines (skips without a QEMU build).

The Python run (`soc run --cores 2 --ms 1500 --set uart=-`) is the reference. Both logs are compared up to the DC's
`RootFactory is started`, with ANSI colours and tick numbers ignored:
- each kind of line comes in the same order: the DC's `[D?]` lines, the CC's `[C?]` lines, the lines without a
  tag (`INIT_DPU.`, the `====` around an assertion: all the CC's in this boot), and the CC's `[CT]` lines, which it
  prints on the UART directly.
- The CC prints its `[CT]` lines at its own time, close to the DC's last line: QEMU runs 200 ms longer, and the
  reference's `[CT]` lines must be the first ones of the QEMU run (none since the accelerometer answers: no
  `Accelerometer Init Error.`, asserted in both).
- How the two cores' lines interleave is not compared: both append to one log ring at their own speed (the Python
  emulator runs them at the same instruction rate, QEMU at host speed), and a `[CT]` line can land inside a DC line.
MTTCG runs 10 times (to catch races between the cores), --single once, --single with -icount once.
QEMU_BOOT_RUNS=N changes the 10.
"""
import difflib
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
KPEMU = [sys.executable, "-I", str(ROOT / "tools/kpemu.py")]
END = r"\[DP\] \d+ \[Main_DC \] RootFactory is started"
ICOUNT = ("--qemu-arg=-icount", "--qemu-arg=shift=0,sleep=off")  # deterministic: 1 ns per instruction
CT = re.compile(r"(?:\x1b\[[0-9;]*m)*\[CT\] \d+ \[[^\]\n]*\] [^\n]*\n")


def normal(line):
    while (bare := re.sub(r"\x1b\[[0-9;]*m", "", line)) != line:  # again: a [CT] line can split an ANSI code
        line = bare
    line = re.sub(r"^(uart: )?(\s*->)?", "", line)
    return re.sub(r"^(\[[A-Z]{2}\]) \d+", r"\1 N", line).strip()


def streams(text, ct_after=False):
    """UART text up to END -> {"CT": [...], "C": [...], "D": [...], "-": [...]} of normalised lines.
    ct_after: the `[CT]` lines after END too."""
    end = re.search(END, text).end()
    out = {"CT": [normal(m.group(0)) for m in CT.finditer(text[:None if ct_after else end] + "\n")],
           "C": [], "D": [], "-": []}
    text = text[:end] + "\n"
    for line in filter(None, map(normal, CT.sub("", text).split("\n"))):
        out[line[1] if re.match(r"\[[CD][A-Z]\]", line) else "-"].append(line)
    return out


def python_uart():
    out = subprocess.run([*KPEMU, "soc", "run", "--cores", "2", "--ms", "1500", "--set", "uart=-"],
                         capture_output=True, text=True, timeout=300).stdout
    return "\n".join(l.split("uart: ", 1)[1] for l in out.splitlines() if "uart: " in l)


def qemu_uart(*mode):
    out = subprocess.run([*KPEMU, "qemu", "run", "--ms", "8000", "--until", END, "--after", "200", *mode],
                         capture_output=True, text=True, timeout=60).stdout
    assert "stop: log:" in out, out[-2000:]
    lines = [re.sub(r"^\s*[\d.]+  ", "", l) for l in out.splitlines() if not l.startswith("stop:")]
    return "\n".join(l for l in lines if not l.startswith("qemu: "))


def main():
    if not QEMU.exists():
        print("skip")
        return
    ref = streams(python_uart())
    assert len(ref["D"]) > 40 and ref["C"], ref
    runs = [()] * int(os.environ.get("QEMU_BOOT_RUNS", 10)) + [("--single",), ("--single", *ICOUNT)]
    for i, mode in enumerate(runs):
        got = streams(qemu_uart(*mode), ct_after=True)
        acc = [l for k in (ref, got) for l in sum(k.values(), []) if "Accelerometer" in l]
        assert not acc, f"run {i}: the CC accelerometer stub did not answer (kp-stub-level.c): {acc[:2]}"
        got["CT"] = got["CT"][:len(ref["CT"])]
        for key in ref:
            diff = "\n".join(difflib.unified_diff(ref[key], got[key], "python", "qemu", lineterm="", n=1))
            assert got[key] == ref[key], f"run {i} {' '.join(mode) or 'mttcg'}, {key} lines:\n{diff}"
    print(f"ok: {len(runs)} runs, {sum(map(len, ref.values()))} lines")


if __name__ == "__main__":
    main()
