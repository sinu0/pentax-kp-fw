"""IMAGE-pool allocations (MemoryPool::Alloc_2 0x4073d680 with pool 0) in movie standby and after a REC start, on the QEMU
`kp` machine (icount) through gdb: one `ALLOC addr size caller` line per allocation and a `FREE addr pool caller` line per free (FUN_4073d7d0), with `=== phase` markers. Emulator only;
probe tool, not a test. Run with `.venv/bin/python -I tools/qemu_pool_probe.py OUT.txt`; needs gdb with Python."""
import subprocess
import sys
import tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import Session

GDBPY = r'''
import gdb
def reg(n): return int(gdb.parse_and_eval("$" + n)) & 0xffffffff
pend, rets = {}, {}
class Ret(gdb.Breakpoint):   # one per return address: a temporary one whose stop() says no is never deleted
    def __init__(self, lr):
        super().__init__(f"*{lr:#x}", internal=True)
        self.lr = lr
    def stop(self):
        if pend[self.lr]:
            sz, caller = pend[self.lr].pop()
            print(f"ALLOC {reg('r0'):#010x} size {sz:#x} caller {caller:#x}", flush=True)
        return False
class Ent(gdb.Breakpoint):
    def stop(self):
        if reg("r2") == 0:
            lr = reg("lr") & ~1
            if lr not in rets:
                rets[lr], pend[lr] = Ret(lr), []
            pend[lr].append((reg("r1"), reg("r3") or lr))
        return False
class Free(gdb.Breakpoint):   # FUN_4073d7d0(mgr, addr, pool, caller)
    def stop(self):
        print(f"FREE {reg('r1'):#010x} pool {reg('r2')} caller {(reg('r3') or reg('lr')) & ~1:#x}", flush=True)
        return False
Ent("*0x4073d680")
Free("*0x4073d7d0")
'''

out = Path(sys.argv[1])
with tempfile.TemporaryDirectory() as td:
    sd = Path(td) / "sd"; sd.mkdir()
    gsock = Path(td) / "gdb"
    (Path(td) / "g.py").write_text(GDBPY)
    with Session(sdcard=sd, lens="kaf", mode="icount", args=["-gdb", f"unix:{gsock},server=on,wait=off"]) as q:
        assert q.wait(r"New Mode Id 1$", 10_000)
        q.run(1700, turbo=True)
        gf = open(out, "w")
        g = subprocess.Popen(["gdb", "-batch", "-nx", "-ex", "set architecture arm", "-ex", "set pagination off",
                              "-ex", f"target remote {gsock}", "-x", str(Path(td) / "g.py"), "-ex", "continue"],
                             stdout=gf, stderr=subprocess.STDOUT)
        q.run(500)
        def mark(s):
            gf.write(f"=== {s} at guest {q.guest_ms()}\n"); gf.flush()
        mark("lever movie")
        q.hold("movie")
        assert q.wait(r"New Mode Id 3$", 20_000)
        q.run(2000)
        mark("REC press")
        at = len(q.log)
        q.hold("swr"); q.run(500); q.hold("swr", False)
        t0 = q.guest_ms()
        while not any("h264: MovieService::BootH264Codec" in l for _, l in q.log[at:]) and q.guest_ms() - t0 < 15000:
            q.run(100)
        mark("after BootH264Codec" if q.guest_ms() - t0 < 15000 else "NO BootH264Codec")
        q.run(3000)
        mark("end")
        g.kill()
        print("mov:", [p.name for p in sd.rglob("*.MOV")])
