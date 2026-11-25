"""RX113 boot supervision (docs/rx113-boot.md): a DC that never does the power-up handshake makes the
RX113 log "HS error, SD BOOT mode." after 2 s + 10 s and hold the DSP powered; a normal boot does not."""
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent.parent))  # -I keeps the repo root off sys.path
from emu.soc.machine import Machine

# dead DC: core 0 never runs, so CpuHandShakeService::HandShake is never called
m = Machine(stubs=["rx113"])
m.cpus[0].halted = True
reason = m.run(ms=20000, until="SD BOOT mode")
assert reason == "log: rx113: HS error, SD BOOT mode.", reason
t_error = m.now_ms
assert abs(t_error - 12000) < 1, t_error
rx = [l for l in m.log if l.startswith("rx113:")]
assert rx == ["rx113: HS Timeout, waiting for DSP_TO_CPU_2 Low.", "rx113: HS Timeout, waiting for DSP_TO_CPU_1 High.",
              "rx113: HS Timeout, waiting for DSP_TO_CPU_1 Low.", "rx113: HS error, SD BOOT mode."], rx
m.run(ms=8000)  # the hold has no timeout: no reset, no power off, no retry
assert m.rx113.state == "sd_boot_hold" and m.rx113.dsp_power
assert len([l for l in m.log if l.startswith("rx113:")]) == 4
print("dead DC:", rx[-1], f"at {t_error:.0f} ms; still holding at {m.now_ms:.0f} ms")

# normal boot: the DC calls HandShake at about 250 ms, well inside the 2 s window
m = Machine()
m.run(ms=2500)
assert m.rx113.state == "active", m.rx113.state
assert not [l for l in m.log if l.startswith("rx113:")]
print("normal boot: handshake in time, state", m.rx113.state)
