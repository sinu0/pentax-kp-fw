#!/usr/bin/env python3
"""Recover function names for the KP fw 1.31 image; writes unpacked/symbols.txt.

Sources: assert call sites (File::Func) in the DC and the CC image, debug command lists, iTRON services,
known functions (docs/emu-plan.md section 2). Weaker sources only fill unnamed functions: unique log strings
(`Class::Method...`, `[Tag] ...`) and vtables (Class::vfunc_<idx>); both read the Ghidra export in unpacked/decomp/.
"""
import re
import struct
import sys
from collections import Counter, defaultdict
from pathlib import Path

import capstone
from capstone import arm

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path
from emu.stubs.itron import SERVICES  # noqa: E402  single source of verified iTRON entries
BIN = ROOT / "unpacked/main.bin"
OUT = ROOT / "unpacked/symbols.txt"
GHIDRA_DIR = ROOT / "unpacked/decomp"  # index.tsv, strings.tsv from tools/ghidra/run.sh
BASE = 0x40000000
# assert, assert_msg: each image has its own copy, same arguments (r2 = file, [sp] = function).
# No Thumb `blx` reaches either pair, so only ARM `bl` is scanned.
ASSERTS = {"DC": (0x40742290, 0x40743b60), "CC": (0x4002a650, 0x4002a740)}  # CC: 0x40020000..0x40300000


# Thumb entries keep their odd address, as in the plan.
KNOWN = {
    0x40331c84: "sns_ctx", 0x40316954: "get_tid",  # core stubs; not in itron.SERVICES
    0x407425a4: "printf", 0x4050f304: "uart_write", 0x4030b511: "vsprintf",
    0x40740b4d: "sprintf", 0x40741954: "Log", 0x407426b8: "Log2",
    0x40742290: "assert", 0x40743b60: "assert_msg", 0x40743c98: "operator_new",
    0x40743d5c: "operator_new_arr", 0x40743d38: "operator_delete",
    0x40743dbc: "operator_delete_arr", 0x4073d680: "MemoryPool::Alloc",
    0x407345b8: "Mutex::Lock", 0x407346c0: "Mutex::Unlock",
    0x40740e74: "EventFlag::Create", 0x407410ec: "EventFlag::Clear",
    0x40741154: "EventFlag::WaitOr", 0x4073f9c0: "memcpy", 0x40748835: "memclr",
    0x40748d6c: "udiv", 0x40748b40: "sdiv", 0x403059f9: "malloc",
    0x40312124: "__scatterload", 0x4031228e: "__rt_entry", 0x40313a3c: "main",
    0x40312158: "__scatterload_copy", 0x40312174: "__scatterload_zero",
    0x4033cedc: "div10", 0x4073fd14: "itron_trace_hook", 0x4073fd18: "itron_trace_hook2",
    0x403ee184: "GetDebugService", 0x4073f0c0: "GetFileService",
    0x403f1800: "GetBackendPipeline",
    0x4002a278: "cc_Log", 0x4002a650: "cc_assert", 0x4002a740: "cc_assert_msg",  # CC copies of Log/assert
    # phase AF-C, CC image (docs/af.md "Phase AF-C"); class = the .cpp range the function sits in
    0x4004e838: "AfCoreComAccessor::ReadSettings", 0x4006236c: "AfFocus::SetInFocusWidth",
    0x40062eb8: "AfFocus::SetCheckFocusWidth", 0x40055914: "AfAuto::AverageMoveSamples",
    0x4005581c: "AfAuto::ClassifyObjectMove", 0x40055a1c: "AfAuto::ObjectMoveDetect",
    0x40083680: "AfOperationAlgorithm::CalcLensTravelDefocus",
    0x400850ec: "AfOperationAlgorithm::SetHoldTime", 0x40085144: "AfOperationAlgorithm::SetHoldJumpLimits",
    0x40085170: "AfOperationAlgorithm::CalcObjectRange", 0x4008537c: "AfOperationAlgorithm::SetObjectWindows",
    0x4008b4f8: "AfOperationAlgorithm::PromoteJumpToMove", 0x4008b6cc: "AfOperationAlgorithm::CalcBlockDynamicState",
    0x4008b9e8: "AfOperationAlgorithm::CalcBlockStaticState", 0x4008bb20: "AfOperationAlgorithm::AnalyzeObjectState",
    0x4008cc70: "AfOperationAlgorithm::CheckHoldTimeout",
    0x40097e18: "AfPredictor::CheckDefocusResult", 0x40098568: "AfPredictor::SumDefocusCorrections",
    0x40098898: "AfPredictor::MeasureDefocus",
}


def cstr(d, addr):
    off = addr - BASE
    if not 0 <= off < len(d):
        return None
    s = d[off:d.find(b"\0", off, off + 256)]
    return s.decode() if s and all(0x20 < c < 0x7f for c in s) else None


def func_start(d, off):
    """Offset of the nearest `push {..,lr}` / `str lr,[sp,#-4]!` at or before off."""
    for o in range(off, max(off - 0x10000, 0), -4):
        w = struct.unpack_from("<I", d, o)[0]
        if (w & 0xffff4000) == 0xe92d4000 or w == 0xe52de004:
            return o
    return None


def words(d):
    return struct.unpack(f"<{len(d) // 4}I", d[:len(d) & ~3])


def bl_sites(d, targets):
    """Offsets of ARM `bl` instructions calling any of targets."""
    for i, w in enumerate(words(d)):
        if (w & 0x0f000000) == 0x0b000000 and w >> 28 != 0xf:
            imm = w & 0xffffff
            if BASE + i * 4 + 8 + ((imm - (imm >> 23 << 24)) << 2) in targets:
                yield i * 4


def track(md, d, start, end):
    """Forward constant tracking from start to end; returns (r2, [sp]) at end."""
    regs, sp0 = {}, None
    for ins in md.disasm(d[start:end], BASE + start):
        ops, m, pc = ins.operands, ins.mnemonic, ins.address + 8
        dst = ops[0].reg if ops and ops[0].type == arm.ARM_OP_REG else None
        val = None
        if m.startswith("ldr") and len(ops) == 2 and ops[1].type == arm.ARM_OP_MEM and ops[1].mem.base == arm.ARM_REG_PC:
            lit = pc + ops[1].mem.disp - BASE  # capstone gives signed disp
            if 0 <= lit < len(d) - 3:
                val = struct.unpack_from("<I", d, lit)[0]
        elif m in ("add", "adr") and len(ops) >= 2 and ops[-1].type == arm.ARM_OP_IMM and (m == "adr" or ops[1].reg == arm.ARM_REG_PC):
            val = (pc & ~3) + ops[-1].imm
        elif m == "sub" and len(ops) == 3 and ops[1].reg == arm.ARM_REG_PC and ops[2].type == arm.ARM_OP_IMM:
            val = pc - ops[2].imm
        elif m == "movw" and ops[1].type == arm.ARM_OP_IMM:
            val = ops[1].imm & 0xffff
        elif m == "movt" and dst in regs:
            val = (regs[dst] & 0xffff) | (ops[1].imm << 16)
        elif m == "mov" and len(ops) == 2 and ops[1].type == arm.ARM_OP_REG:
            val = regs.get(ops[1].reg)
        elif m == "str" and ops[1].type == arm.ARM_OP_MEM and ops[1].mem.base == arm.ARM_REG_SP and ops[1].mem.disp == 0 and not ops[1].mem.index:
            sp0 = regs.get(ops[0].reg)
            continue
        if m.startswith("bl"):
            for r in (arm.ARM_REG_R0, arm.ARM_REG_R1, arm.ARM_REG_R2, arm.ARM_REG_R3, arm.ARM_REG_R12):
                regs.pop(r, None)
            continue
        for r in ins.regs_access()[1]:
            regs.pop(r, None)
        if dst is not None and val is not None:
            regs[dst] = val
    return regs.get(arm.ARM_REG_R2), sp0


def from_asserts(d, targets):
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    md.detail = True
    votes = defaultdict(Counter)
    for off in bl_sites(d, targets):
        start = func_start(d, off)
        if start is None:
            continue
        r2, sp0 = track(md, d, start, off)
        file, func = cstr(d, r2) if r2 else None, cstr(d, sp0) if sp0 else None
        if file and func:
            file = re.split(r"[/\\]", file)[-1].removesuffix(".cpp")
            votes[BASE + start][f"{file}::{func}"] += 1
    return {a: c.most_common(1)[0][0] for a, c in votes.items()}


def from_cmd_lists():
    out = {}
    for f in ("cmd_dc.txt", "cmd_cc.txt"):
        for line in (ROOT / "unpacked/res/A" / f).read_text().splitlines():
            name, _, addr = line.partition(",")
            if addr.strip():
                out[int(addr, 16)] = name.strip()
    return out


def from_itron():
    return {addr: name for name, (addr, _fncd, _fn) in SERVICES.items()}


LOG_RE = re.compile(r"(?:([A-Za-z_]\w*)::(~?[A-Za-z_]\w*)|\[([A-Za-z_]\w*)\])")


def ghidra_tsv(name):
    """Rows of a Ghidra export (tools/ghidra/run.sh) without the header; [] before the first run."""
    path = GHIDRA_DIR / name
    if not path.exists():
        print(f"{name}: missing, run tools/ghidra/run.sh first")
        return []
    return [line.split("\t") for line in path.read_text().splitlines()[1:]]


def from_log_strings():
    """Functions that alone reference a string starting with Class::Method or [Tag] (Ghidra strings.tsv).

    [Tag] only names the module, Tag::fn_<addr>: the text after it often names a callee, not the caller.
    """
    users, text = defaultdict(set), {}
    for func, _name, saddr, s in ghidra_tsv("strings.tsv"):
        if m := LOG_RE.match(s):
            users[saddr].add(int(func, 16))
            text[saddr] = f"{m[1]}::{m[2]}" if m[1] else f"{m[3]}::"
    names = defaultdict(set)
    for saddr, fs in users.items():
        if len(fs) == 1:
            names[next(iter(fs))].add(text[saddr])
    out = {}
    for a, ns in names.items():
        full = {n for n in ns if not n.endswith("::")}
        if len(full) == 1:
            out[a] = full.pop()
        elif not full and len(ns) == 1:
            out[a] = f"{ns.pop()}fn_{a:08x}"
    return out


def from_vtables(w, syms):
    """Runs of function pointers after a 0 word (vtable header) with a named Class::Method entry.

    The run's most common class names its other entries; a function seen in several classes stays unnamed.
    """
    starts = {int(row[0], 16) for row in ghidra_tsv("index.tsv")}
    classes = defaultdict(dict)  # func -> {class: idx}
    i = 0
    while i < len(w):
        j = i
        while j < len(w) and w[j] & ~1 in starts:
            j += 1
        run = w[i:j]
        named = Counter(syms[v].rpartition("::")[0] for v in run if "::" in syms.get(v, ""))
        if len(run) >= 2 and i and w[i - 1] == 0 and named:
            cls = named.most_common(1)[0][0]
            for idx, v in enumerate(run):
                classes[v].setdefault(cls, idx)
        i = j + 1
    return {v: f"{cls}::vfunc_{idx}" for v, c in classes.items() if len(c) == 1 and v not in syms
            for cls, idx in c.items()}


def main():
    d = BIN.read_bytes()
    sources = {f"asserts {img}": from_asserts(d, targets) for img, targets in ASSERTS.items()}
    sources |= {"cmd": from_cmd_lists(), "itron": from_itron(), "known": KNOWN}
    syms = {}
    for name, src in sources.items():  # later sources win: hand-verified names last
        print(f"{name}: {len(src)}")
        syms.update(src)
    weak = (("log strings", from_log_strings()), ("vtables", from_vtables(words(d), syms)))  # both see strong names only
    for name, src in weak:
        new = {a: n for a, n in src.items() if a not in syms}
        print(f"{name}: {len(src)} ({len(new)} new)")
        syms |= new
    seen = Counter()
    lines = []
    for addr in sorted(syms):
        name = syms[addr]
        seen[name] += 1
        lines.append(f"{name if seen[name] == 1 else f'{name}_{seen[name]}':<32},   0x{addr:08x}\r\n")
    OUT.write_text("".join(lines), newline="")
    print(f"wrote {len(lines)} symbols to {OUT}")
    for a, n in ((0x409aaad0, "GetMaxBitRate"), (0x4099ce0c, "IconDecode"), (0x4099cc1c, "HuffmanDecode"), (0x40316954, "get_tid")):
        assert n in syms.get(a, ""), f"missing {n} at 0x{a:08x}: {syms.get(a)}"
    for a, n in ((0x40097b20, "AfPredictor::Create"), (0x40073eb8, "AfMovableObject::MovableObjectProcess")):  # CC
        assert syms.get(a) == n, f"missing {n} at 0x{a:08x}: {syms.get(a)}"
    assert len(lines) >= 2000, len(lines)


if __name__ == "__main__":
    main()
