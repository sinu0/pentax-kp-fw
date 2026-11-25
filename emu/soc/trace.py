"""Function-entry tracing for the level-2 emulator: which known functions run, per core, and when.

    from emu.soc import trace
    t = trace.Trace(m, window=(1200, 1600))   # window optional: also record the call order in it
    m.run(ms=2000)
    t.write("unpacked/traces/menu.tsv")       # + menu.seq.txt when a window was given

Function starts come from unpacked/decomp/index.tsv (Ghidra, ~51k). One block hook per core covers
all code; it fires at the start of every translation block, and a block that starts at a known
function start is counted. Nothing is installed unless a Trace is made.
shortcut: an entry reached by falling through from the previous function (not a branch target) is
missed, since it is not a block start; rare in compiled code.

TSV: core, addr, name, file (under unpacked/decomp/), first_ms, hits; rows sorted by core, first_ms.
seq.txt: `ms core depth name (addr)` per entry in the window. depth comes from the stack pointer
(an entry with a lower sp than the open ones is nested in them); task switches and tail calls
reset or skew it, so read it as a hint. Only the first SEQ_REPEAT entries of a function per core are kept.
"""
import ctypes

from unicorn import UC_HOOK_BLOCK
from unicorn.arm_const import UC_ARM_REG_SP
from unicorn.unicorn_py3.unicorn import HOOK_CODE_CFUNC, uclib

from emu.core import ROOT

INDEX = ROOT / "unpacked" / "decomp" / "index.tsv"
CODE_RANGE = (0x01000000, 0x41FFFFFF)  # low-RAM vectors and the whole main.bin image with its RAM copy
SEQ_REPEAT = 20  # seq.txt keeps a function's first 20 entries per core in the window; polling loops would fill gigabytes


def load_index(path=INDEX):
    """{addr: (name, file)} for every function in index.tsv."""
    funcs = {}
    with open(path) as f:
        next(f)
        for line in f:
            addr, name, _size, _callers, file = line.rstrip("\n").split("\t")
            funcs[int(addr, 16)] = (name, file)
    return funcs


class Trace:
    def __init__(self, machine, window=None, index=INDEX):
        """window: (start_ms, end_ms) to also record the entry order in, or None."""
        self.m, self.window = machine, window
        self.funcs = load_index(index)
        self.hits = [{} for _ in machine.cpus]    # per core: addr -> count
        self.first = [{} for _ in machine.cpus]   # per core: addr -> guest ms of the first hit
        self.seq = []                             # (ms, core, depth, addr) inside the window
        self._cbs = []
        for cpu in machine.cpus:
            # quirk: the binding's hook wrapper doubles the cost of this hot callback; register the C callback directly
            cb = HOOK_CODE_CFUNC(self._callback(cpu))
            handle = ctypes.c_size_t()
            err = uclib.uc_hook_add(cpu.uc._uch, ctypes.byref(handle), UC_HOOK_BLOCK, cb, None,
                                    ctypes.c_uint64(CODE_RANGE[0]), ctypes.c_uint64(CODE_RANGE[1]))
            assert err == 0, f"uc_hook_add failed: {err}"
            self._cbs.append(cb)   # ctypes callbacks must outlive the hook
            cpu.uc.ctl_flush_tb()  # code translated before the hook ignores it

    def _callback(self, cpu):
        funcs, hits, first, m, window, seq = self.funcs, self.hits[cpu.index], self.first[cpu.index], self.m, self.window, self.seq
        core, sps, inwin = cpu.index, [], {}  # sps: sp at each open entry (for depth); inwin: entries in the window

        def on_block(_uc, start, _size, _data):
            if start not in funcs:
                return
            n = hits.get(start)
            if n is None:
                hits[start] = 1
                first[start] = m.now_ms
            else:
                hits[start] = n + 1
            if window and window[0] <= (ms := m.now_ms) < window[1]:
                sp = cpu._get(UC_ARM_REG_SP)
                while sps and sps[-1] <= sp:  # returned from, or a sibling of, the last open entry
                    sps.pop()
                sps.append(sp)
                k = inwin[start] = inwin.get(start, 0) + 1
                if k <= SEQ_REPEAT:
                    seq.append((ms, core, len(sps) - 1, start))
        return on_block

    def rows(self):
        """(core, addr, name, file, first_ms, hits), by core and first hit."""
        out = []
        for core, hits in enumerate(self.hits):
            first = self.first[core]
            for addr in sorted(hits, key=first.get):
                name, file = self.funcs[addr]
                out.append((core, addr, name, file, first[addr], hits[addr]))
        return out

    def write(self, path):
        path = str(path)
        with open(path, "w") as f:
            f.write("core\taddr\tname\tfile\tfirst_ms\thits\n")
            for core, addr, name, file, ms, n in self.rows():
                f.write(f"{core}\t{addr:08x}\t{name}\t{file}\t{ms:.3f}\t{n}\n")
        if self.window:
            seq = path[:-4] if path.endswith(".tsv") else path
            with open(seq + ".seq.txt", "w") as f:
                for ms, core, depth, addr in self.seq:
                    f.write(f"{ms:9.3f} {core} {depth:2d} {'  ' * min(depth, 30)}{self.funcs[addr][0]} ({addr:08x})\n")
