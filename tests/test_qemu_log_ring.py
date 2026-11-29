"""The DC's Log task must not read a log entry the CC is still writing (the DC Data Abort at 0x4074867c).

Both cores write the log ring at 0x413b0000 under the inter-core lock; the DC's Log task reads it without the lock,
and the CC moves the write index before it stores each byte. A vCPU stopped in the middle of an entry (a time slice
under -icount, a host preemption under MTTCG) let the DC format a half-written entry: strcmp(NULL, "OVF") on its task
name, or a stale pointer (docs/qemu-plan.md). `cc-log-stall` stops the CC there for 100 ms on purpose; the log must go
on without an abort.
Run: .venv/bin/python -I tests/test_qemu_log_ring.py (about 15 s)
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

ABORT = r"Data Abort|Prefetch Abort|exc <"


def main():
    if not QEMU.exists():
        print("skip")
        return
    with Session(mode="icount") as q:
        assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
        at = len(q.log)
        q.qom_set("/machine", "cc-log-stall", 100)
        q.run(2000)
        # the idle firmware logs little now that the CC's thermistors answer (its "AD-Code 0" errors were the traffic):
        # MENU in and out makes both cores log after the stall
        for _ in range(2):
            q.press("menu", 120)
            q.run(1500)
        tail = q.log[at:]
        assert any("cc-log-stall" in line for _, line in tail), "the CC wrote no log entry in 2 s"
        text = "\n".join(line for _, line in tail)
        assert not re.search(ABORT, text), text[-1500:]
        stall = next(i for i, (_, line) in enumerate(tail) if "cc-log-stall" in line)
        assert sum(not line.startswith("qemu: ") for _, line in tail[stall:]) > 3, "the log stopped after the stall"
    print("ok: the DC's Log task waits for the CC's entry")


if __name__ == "__main__":
    main()
