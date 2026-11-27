"""The CC's 1 ms tick (reload timer 1, GIC 129, `cc_service` tap) under -icount with QMP calls in between (stop/cont, qom-set,
qom-get every 10 guest ms, as the tests do): every gap over 1.5 ms is the firmware's own flash exchange, not the emulator.
CMainApplication::WaitFlashCom (`flash_com` tap, about every 128 ms) disables every CC interrupt but the global timer (GIC 27)
and waits 4.5 ms on it (comparator 451000 counts); the tick comes back right after. docs/af-loop-model.md 7.
Run: .venv/bin/python -I tests/test_qemu_cc_tick.py. Skips without a QEMU build."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

AF = "/machine/kp-af"
TAP = re.compile(r"af: (\d+) ns (cc_service|flash_com)\b")


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with Session(mode="icount", lens="kaf") as q:
        assert q.wait(r"New Mode Id 1$", 20_000), q.text()[-1500:]
        q.run(1700, turbo=True)
        n = len(q.log)
        q.qom_set(AF, "log", 1)
        for i in range(40):                      # 400 guest ms
            if i % 3 == 0:
                q.qmp.call("stop")
                q.qmp.call("cont")
            elif i % 3 == 1:
                q.qom_set(AF, "target", q.qom_get(AF, "pos"))
            q.run(10)
        q.qom_set(AF, "log", 0)
        ev = [(int(m[1]) / 1e6, m[2]) for _, line in q.log[n:] if (m := TAP.search(line))]
    ticks = [t for t, name in ev if name == "cc_service"]
    flash = [t for t, name in ev if name == "flash_com"]
    assert len(ticks) > 300, f"{len(ticks)} ticks in 400 guest ms"
    gaps = [(a, b) for a, b in zip(ticks, ticks[1:]) if b - a > 1.5]
    for a, b in gaps:
        print(f"tick gap {a:.2f} -> {b:.2f} ms ({b - a:.2f}), flash exchange at {[round(t, 2) for t in flash if a < t < b]}")
        assert any(a < t < b for t in flash), f"tick gap {a:.2f} -> {b:.2f} ms without the flash exchange"
        assert b - a < 6.5, f"tick gap {a:.2f} -> {b:.2f} ms longer than the 4.5 ms exchange wait"
    print(f"{len(ticks)} ticks, {len(flash)} flash exchanges, {len(gaps)} gaps over 1.5 ms")
    print("ok")


if __name__ == "__main__":
    main()
