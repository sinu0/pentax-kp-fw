"""tests/test_soc_rx113_boot.py on QEMU (docs/rx113-boot.md): a DC that never does the power-up handshake makes the RX113 log
"HS error, SD BOOT mode." after 2 s + 10 s and keep holding; a normal boot does not. The dead DC is the SD Writer (boot pins held
low), which never calls CpuHandShakeService::HandShake either. About 45 s."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

TIMEOUTS = ["rx113: HS Timeout, waiting for DSP_TO_CPU_2 Low.", "rx113: HS Timeout, waiting for DSP_TO_CPU_1 High.",
            "rx113: HS Timeout, waiting for DSP_TO_CPU_1 Low.", "rx113: HS error, SD BOOT mode."]


def rx113(q):
    return [line[6:] for _, line in q.log if line.startswith("qemu: rx113:")]


def main():
    if not QEMU.exists():
        print("skip")
        return
    with Session(args=["-global", "kp-gpio.held-pins=7"]) as q:
        while not (rx113(q)[-1:] == TIMEOUTS[-1:]):
            assert q.guest_ms() < 20_000, rx113(q)
            q.run(100)
        t_error = q.guest_ms()
        assert 12_000 <= t_error < 12_400, t_error
        assert rx113(q) == TIMEOUTS, rx113(q)
        q.run(8000)  # the hold has no timeout: no reset, no power off, no retry
        assert rx113(q) == TIMEOUTS, rx113(q)
        print(f"dead DC: {TIMEOUTS[-1]} at {t_error:.0f} ms; still holding 8 s later")
    with Session() as q:  # the DC calls HandShake at about 250 ms, well inside the 2 s window
        q.run(2500)
        assert "New Mode Id 1" in q.text() and not rx113(q), rx113(q)
        print("normal boot: handshake in time")


if __name__ == "__main__":
    main()
