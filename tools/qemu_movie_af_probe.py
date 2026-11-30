"""Movie AF / movie RAM probe on the QEMU `kp` machine (icount, lens kaf), gdb attached from reset (docs/af.md
"Scan engine in QEMU", docs/mjpeg-video.md `ssd+0x94`, docs/stage4-stage6.md). Emulator only; probe tool, not a test.
Run: `TMPDIR=ext/tmp/x OUT=ext/tmp/x/run [env] .venv/bin/python -I tools/qemu_movie_af_probe.py`; writes OUT.gdb.txt
(one line per event below) and OUT.log.txt (UART/stub log). Needs gdb with Python. Lines: SSDSET/SSDGET (`ssd+0x94`),
SEL (engine choice in 0x405cbfb0), SCAN (scan engine per frame: phase, sub-state, fast drive +0xed4, +0xd0, +0xda),
CLASSIC (classic wobble +0xc4), HIT DEAD_* (0x40922d70 / 0x40922874), ALLOC/FREE (IMAGE pool), FLAGSET (service flag).
    SCAN=1    0x406c9d08 returns 1: the lens answers 0x820b with bit 2 (scan engine)
    DISP=1    the AF service sees display state 0x1a (movie recording): movie AF-C from a half press in movie standby
    VSWAIT=1  the AF service waits for the VSYNC frame event, not the AF unit's (factor 0x8000000f, GIC 64; QEMU raises
              it since 2026-11-30, kp-stub-liveview.c af_irq: only for an older build)
    MAF=1     mode information field 4 = 2 at REC start (StartContrastAfMovieRec); CODEC=1 skips BootH264Codec's two waits
    WATCH=1   write watchpoints on LVA +0x59c / +0x5a0 (address as under icount)
    HALF=1 [HALF_MS] half press in standby; REC=1 [DELTA2, HALFREC, REC_MS] full press; DELTA subject offset (pulses)"""
import os
import subprocess
import sys
import time
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import emu.targets.qemu as Q  # noqa: E402

OUT = os.environ["OUT"]
SCAN = os.environ.get("SCAN") == "1"
GDBPY = r'''
import gdb
SCAN, MAF, CODEC, DISP, WATCH, VSWAIT = %d, %d, %d, %d, %d, %d
inf = gdb.selected_inferior()
def reg(n): return int(gdb.parse_and_eval("$" + n)) & 0xffffffff
def u8(a): return inf.read_memory(a, 1).tobytes()[0]
def u16(a): return int.from_bytes(inf.read_memory(a, 2).tobytes(), "little")
def u32(a): return int.from_bytes(inf.read_memory(a, 4).tobytes(), "little")
cnt = {}
def P(s): print(s, flush=True)
class B(gdb.Breakpoint):
    def __init__(self, a, name, fn=None):
        super().__init__("*%%#x" %% a, internal=True); self.name, self.fn = name, fn
    def stop(self):
        cnt[self.name] = cnt.get(self.name, 0) + 1
        if self.fn: self.fn(self, cnt[self.name])
        return False
last = {}
def ssdset(b, n): P("SSDSET n=%%d obj=%%#x r1=%%#x old=%%#x lr=%%#x" %% (n, reg("r0"), reg("r1"), u16(reg("r0") + 0x94), reg("lr")))
def ssdget(b, n):
    k = (reg("lr"), u16(reg("r0") + 0x94))
    if k not in last.setdefault("get", set()):
        last["get"].add(k); P("SSDGET n=%%d obj=%%#x val=%%#x lr=%%#x" %% (n, reg("r0"), k[1], k[0]))
def sel(b, n):
    s = reg("r0"); k = (u8(s + 0xbf74), u8(s + 0xbf7a), u8(s + 0x3edc), u8(s + 0xbf75))
    if last.get("sel") != k: last["sel"] = k; P("SEL n=%%d svc=%%#x bf74=%%d bf7a=%%d 3edc=%%d bf75=%%d" %% ((n, s) + k))
def lensbit(b, n):
    if SCAN:
        gdb.execute("set $r0 = 1"); gdb.execute("set $pc = $lr")
    if n <= 3: P("LENSBIT n=%%d lr=%%#x forced=%%d" %% (n, reg("lr"), SCAN))
def scan(b, n):
    w = reg("r0")
    k = (u8(w + 0x1ac), u8(w + 0x1ad), u8(w + 0xed4), u16(w + 0xd0), u16(w + 0xda), u16(w + 0xce), u16(w + 0xf0), u16(w + 0xfc))
    P("SCAN n=%%d w=%%#x ph=%%d sub=%%d ed4=%%d d0=%%d da=%%d ce=%%d f0=%%d fc=%%d lens=%%d vs=%%d af=%%d" %% ((n, w) + k + (u16(0x43005a60 + 0x3f30), cnt.get("vsnotify", 0), cnt.get("afnotify", 0))))
def bit1(b, n):
    if reg("r0") == 0x43005a60 + 0x50 and reg("r1") & 3:
        k = (reg("r1"), reg("lr"))
        if k not in last.setdefault("bit", set()): last["bit"].add(k); P("FLAGSET bits=%%#x lr=%%#x" %% k)
B(0x40741084, "flagset", bit1)
B(0x405cf04c, "vsnotify", None)
B(0x405cf040, "afnotify", None)   # AF unit frame interrupt (factor 0x8000000f) -> flag value 2
def classic(b, n):
    w = reg("r0"); P("CLASSIC n=%%d w=%%#x c4=%%d" %% (n, w, u8(w + 0xc4)))
def any_(b, n): P("HIT %%s n=%%d r0=%%#x r1=%%#x r2=%%#x lr=%%#x" %% (b.name, n, reg("r0"), reg("r1"), reg("r2"), reg("lr")))
def first(b, n):
    if n <= 3 or n %% 100 == 0: any_(b, n)
B(0x409f9d28, "SGprogram(sync=r1)", any_)
B(0x40a5d518, "ssdset", ssdset)
B(0x40a5d510, "ssdget", ssdget)
B(0x405cbfb0, "sel", sel)
B(0x406c9d08, "lensbit", lensbit)
B(0x405cbb90, "scanstart", first)
B(0x405cbe54, "classicstart", first)
B(0x40921a7c, "scan", scan)
B(0x4091e154, "classic", classic)
B(0x4091e58c, "scanrestart", any_)
B(0x40922d70, "DEAD_40922d70", any_)
B(0x40922874, "DEAD_40922874", any_)
def maf(b, n):
    P("MAFINFO n=%%d r0=%%d forced=%%d" %% (n, reg("r0"), MAF))
    if MAF: gdb.execute("set $r0 = 2")
B(0x4052692c, "maf", maf)
def codec(b, n):
    lr = reg("lr")
    if CODEC and 0x408e6420 <= lr < 0x408e6670 and reg("r1") == 0x200:
        P("CODECSKIP n=%%d lr=%%#x" %% (n, lr)); gdb.execute("set $r0 = 0"); gdb.execute("set $pc = $lr")
B(0x40741154, "waitor2", codec)
B(0x408e3c8c, "StartH264Encode", any_)
B(0x406cd8c4, "StartContrastAfMovieRec", any_)
B(0x406cd708, "OnActionRequest7wrap", any_)
B(0x408e985c, "UpdateStream", first)
pend, rets = {}, {}
class Ret(gdb.Breakpoint):
    def __init__(self, lr):
        super().__init__("*%%#x" %% lr, internal=True); self.lr = lr
    def stop(self):
        if pend[self.lr]:
            sz, caller = pend[self.lr].pop()
            P("ALLOC %%#010x size %%#x caller %%#x" %% (reg("r0"), sz, caller))
        return False
class Ent(gdb.Breakpoint):
    def stop(self):
        if reg("r2") == 0:
            lr = reg("lr") & ~1
            if lr not in rets:
                rets[lr], pend[lr] = Ret(lr), []
            pend[lr].append((reg("r1"), reg("r3") or lr))
        return False
class Fr(gdb.Breakpoint):
    def stop(self):
        if reg("r2") == 0: P("FREE %%#010x caller %%#x" %% (reg("r1"), (reg("r3") or reg("lr")) & ~1))
        return False
Ent("*0x4073d680", internal=True)
Fr("*0x4073d7d0", internal=True)
wp = {}
class W(gdb.Breakpoint):
    def __init__(self, a, name):
        self.a, self.wname = a, name
        super().__init__("*(int *)%%#x" %% a, type=gdb.BP_WATCHPOINT, wp_class=gdb.WP_WRITE, internal=True)
    def stop(self):
        k = (self.wname, u32(self.a), reg("pc"))
        if k not in wp: wp[k] = 1; P("WATCH %%s %%#x = %%#x pc=%%#x lr=%%#x" %% (self.wname, self.a, k[1], k[2], reg("lr")))
        return False
if WATCH:
    W(0x42febbe8, "lva+0x59c"); W(0x42febbec, "lva+0x5a0")   # LVA 0x42feb64c under icount (deterministic)
def lva(b, n):
    s = reg("r0")
    P("LVAAPPLY n=%%d lva=%%#x 59c=%%#x 5a0=%%#x 590=%%#x lr=%%#x" %% (n, s, u32(s + 0x59c), u32(s + 0x5a0), u32(s + 0x590), reg("lr")))
B(0x4069cc5c, "lvaapply", lva)
def afmode(b, n):
    any_(b, n)
    if DISP: gdb.execute("set *(unsigned char *)(%%#x) = 1" %% (reg("r0") + 0x3edc))
B(0x405cefcc, "afmode", afmode)
def disp(b, n):
    if n <= 3: P("DISPSTATE n=%%d r0=%%#x forced=%%d" %% (n, reg("r0"), DISP))
    if DISP: gdb.execute("set $r0 = 0x1a")
def dsptab(b, n):
    # GetDisplayState returns the index of DspStateInformation id 1 in this table (helper+0x60, 49 entries)
    if n == 1: P("DSPTAB " + " ".join("%%x" %% u32(reg("r0") + 0x60 + 4 * i) for i in range(49)))
B(0x4070ab74, "dsptab", dsptab)
B(0x405cc3c8, "dispstate", disp)
B(0x405ce5cc, "dispstate2", disp)   # the per-frame refresh of +0x3edc in the service loop
def afwait(b, n):
    # FUN_405ce420 waits for flag bit 2 = factor 0x8000000f (AF unit frame end, GIC 64); VSWAIT: wait for the VSYNC
    # frame event (bit 1, FUN_405ce3d4) instead, as before kp-stub-liveview raised it
    if n <= 3: P("AFWAIT n=%%d lr=%%#x" %% (n, reg("lr")))
    if VSWAIT: gdb.execute("set $pc = 0x405ce3d4")
B(0x405ce420, "afwait", afwait)
'''

gf = open(OUT + ".gdb.txt", "w")
g = None
orig = Q.Qmp.call
def call(self, command, **args):
    """Session's first `cont` (QEMU started with -S): attach gdb at reset instead; its `continue` starts the guest."""
    global g
    if command == "cont" and g is None:
        sock = Path(sess.tmp.name) / "gdb"
        gp = Path(sess.tmp.name) / "g.py"
        gp.write_text(GDBPY % (SCAN, os.environ.get("MAF") == "1", os.environ.get("CODEC") == "1", os.environ.get("DISP") == "1", os.environ.get("WATCH") == "1", os.environ.get("VSWAIT") == "1"))
        g = subprocess.Popen(["gdb", "-batch", "-nx", "-ex", "set architecture arm", "-ex", "set pagination off",
                              "-ex", f"target remote {sock}", "-x", str(gp), "-ex", "continue"],
                             stdout=gf, stderr=subprocess.STDOUT)
        for _ in range(300):
            time.sleep(0.1)
            if "Continuing" in open(OUT + ".gdb.txt").read(): break
        return {}
    return orig(self, command, **args)
Q.Qmp.call = call

def mark(s):
    gf.write(f"=== {s} at guest {sess.guest_ms()} pos {sess.qom_get('/machine/kp-af', 'pos')} "
             f"vsync-ns {sess.qom_get('/machine/kp-liveview', 'vsync-ns')}\n"); gf.flush()

sd = Path(os.environ["TMPDIR"]) / "sd"; sd.mkdir(exist_ok=True)
sess = Q.Session(sdcard=sd, lens="kaf", mode="icount")
# the gdb socket lives in the session's temp dir, which exists only from __enter__ on
_orig_start = Q.Session._start
def _start(self):
    self.args = ["-gdb", f"unix:{Path(self.tmp.name) / 'gdb'},server=on,wait=off"]
    return _orig_start(self)
Q.Session._start = _start
with sess as q:
    assert q.wait(r"New Mode Id 1$", 15_000), q.text()[-1500:]
    q.run(1700, turbo=True)
    mark("lever movie")
    q.hold("movie")
    assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
    q.run(3000)
    mark("standby 3 s")
    d = int(os.environ.get("DELTA", "0"))
    if d:
        q.qom_set("/machine/kp-af", "target", q.qom_get("/machine/kp-af", "pos") + d); q.run(200)
        mark(f"subject {d:+d}")
    if os.environ.get("HALF"):
        q.hold("sws"); q.run(int(os.environ.get("HALF_MS", 4000))); mark("half held"); q.hold("sws", False); q.run(1000)
        mark("half released")
    if os.environ.get("REC"):
        at = len(q.log)
        q.hold("swr"); q.run(500); q.hold("swr", False)
        mark("REC pressed")
        if d2 := int(os.environ.get("DELTA2", "0")):
            q.run(1500); q.qom_set("/machine/kp-af", "target", q.qom_get("/machine/kp-af", "pos") + d2); mark(f"subject {d2:+d} during REC")
        if os.environ.get("HALFREC"):
            q.run(500); q.hold("sws"); mark("half press in REC"); q.run(int(os.environ.get("HALF_MS", 6000)))
            q.hold("sws", False); mark("half released in REC")
        q.run(int(os.environ.get("REC_MS", 6000)))
        mark("after REC")
    q.run(500)
    mark("end")
    g.kill()
    with open(OUT + ".log.txt", "w") as f:
        for t, l in q.log: f.write(f"{int(t)} {l}\n")
    print("mov:", [p.name for p in sd.rglob("*.MOV")])
