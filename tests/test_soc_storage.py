"""Acceptance: a byte of res/B/Mode.bin (given its real size, 128) and of res/B/LogData.bin reaches the firmware."""
import shutil, sys, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path
from emu.soc.machine import Machine
from emu.soc.stubs import files as F
SRC = ROOT / "unpacked"

def run(mode_byte, log_byte):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "main.bin").symlink_to(SRC / "main.bin")
        shutil.copytree(SRC / "res", root / "res")
        mode = bytearray(range(128)); mode[5] = mode_byte
        (root / "res/B/Mode.bin").write_bytes(mode)
        log = bytearray((SRC / "res/B/LogData.bin").read_bytes()); log[7] = log_byte
        (root / "res/B/LogData.bin").write_bytes(log)
        m = Machine(root=root, stubs=["nand", "flash", "files"])
        dc, names, got = m.cpus[0], {}, {}
        def on_open(cpu):
            name, out, lr = m.cstr(cpu.arg(1)), cpu.arg(3), cpu.reg("lr")
            def after(cpu):
                dc.untap(lr, after); names[m.r32(out)] = name
            dc.tap(lr, after)
        def on_read(cpu):
            h, buf, n, lr = cpu.arg(1), cpu.arg(2), cpu.arg(3), cpu.reg("lr")
            def after(cpu):
                dc.untap(lr, after); got.setdefault(names.get(h), m.read(buf, n))
            dc.tap(lr, after)
        dc.tap(F.OPEN, on_open); dc.tap(F.READ, on_read)
        reason = m.run(ms=2000, until="FileSystem is started")
        assert reason.startswith("log:"), reason
        opens = [l for l in m.log if l.startswith("files: open B:")]
        return got, opens, m.state_hash()

a, opens, ha = run(5, 0xAA)
b, _, hb = run(0x77, 0xAA)
c, _, hc = run(5, 0xBB)
a2, _, ha2 = run(5, 0xAA)
print("\n".join(opens))
mode_a, mode_b = a["B:\\Mode.bin"], b["B:\\Mode.bin"]
print("Mode.bin read by firmware:", len(mode_a), "bytes; byte 5:", hex(mode_a[5]), "->", hex(mode_b[5]))
assert mode_a[5] == 5 and mode_b[5] == 0x77 and mode_a[:5] == mode_b[:5] and mode_a[6:] == mode_b[6:]
assert a["B:\\LogData.bin"][7] == 0xAA and c["B:\\LogData.bin"][7] == 0xBB
assert ha == ha2, "same files, different state"
print("state differs: Mode edit", ha != hb, "; LogData edit", ha != hc)
assert ha != hb
print("ok: edits reach the firmware; equal inputs give equal state_hash", ha[:12])
