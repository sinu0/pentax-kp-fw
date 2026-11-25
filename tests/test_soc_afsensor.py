"""CC AF-sensor start-up (emu/soc/stubs/afsensor.py): M100 found, its pins answer, integrations end (~5 s wall)."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.soc.machine import Machine

BAD = re.compile(r"Af\w*\.cpp|_ERROR|M100 is not connected|Communication NG|StartUp NG|INT1 ")

for lens in ("none", "kaf"):
    m = Machine(cores=2, board={"lens": lens})
    reason = m.run(ms=2000, until=r"M100 Communication")
    assert reason.startswith("log:"), reason
    start = m.now_ms
    m.run(ms=300)  # about eight integrate / read-out rounds after start-up
    cc = [line for line in m.log if "cc_Log" in line]
    assert any("M100 Communication OK" in line for line in cc), cc[-5:]
    bad = [line for line in cc if BAD.search(line)]
    assert not bad, bad[:6]
    print(f"soc afsensor ok: lens={lens}, M100 start-up OK at {start:.1f} ms, no AF errors for 300 ms")
