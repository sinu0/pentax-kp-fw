#!/usr/bin/env python3
"""Recover function names for the KP fw 1.31 image; writes unpacked/symbols.txt.

Sources: assert call sites (File::Func), debug command lists, iTRON services,
known functions (docs/emu-plan.md section 2).
"""
import re
import struct
from collections import Counter, defaultdict
from pathlib import Path

import capstone
from capstone import arm

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "unpacked/main.bin"
OUT = ROOT / "unpacked/symbols.txt"
BASE = 0x40000000
ASSERTS = (0x40742290, 0x40743b60)

ITRON = """del_tsk=0x40327328 ext_tsk=0x40316bb4 ter_tsk=0x40316488 slp_tsk=0x40426768 tslp_tsk=0x40331e0c
wup_tsk=0x40426848 can_wup=0x40331d20 sus_tsk=0x40316348 rsm_tsk=0x403e46c4 dly_tsk=0x4046c4d0
del_sem=0x403e437c sig_sem=0x4049073c wai_sem=0x404c75ec pol_sem=0x403e441c del_flg=0x4046c270
del_mbx=0x4034bd5c set_tim=0x40315860 get_tim=0x40490838 del_cyc=0x4034c07c sta_cyc=0x403e47b8
stp_cyc=0x403e48a8 rot_rdq=0x4031578c get_tid=0x40316954 loc_cpu=0x403e45f0 unl_cpu=0x403e462c
dis_dsp=0x4043eacc ena_dsp=0x4043eb2c sns_ctx=0x40331c84 sns_loc=0x40326e88 ref_sys=0x40331c04
ref_cfg=0x403e4160 del_mtx=0x403155bc unl_mtx=0x40326da0 del_mpl=0x404c734c del_alm=0x4034bfd8
stp_alm=0x4034c1fc acre_tsk=0x40326f38 acre_sem=0x403e42a4 acre_flg=0x4046c194 acre_mbx=0x4034bb68
acre_mtx=0x40315404 acre_mpf=0x4034da7c acre_mpl=0x4049062c acre_cyc=0x4034bec8 acre_alm=0x4034bdec
tloc_mtx=0x40326b08"""

# Thumb entries keep their odd address, as in the plan.
KNOWN = {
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


def bl_sites(d, targets):
    """Offsets of ARM `bl` instructions calling any of targets."""
    words = struct.unpack(f"<{len(d) // 4}I", d[:len(d) & ~3])
    for i, w in enumerate(words):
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


def from_asserts(d):
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    md.detail = True
    votes = defaultdict(Counter)
    for off in bl_sites(d, ASSERTS):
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
    return {int(a, 16): n for n, a in (p.split("=") for p in ITRON.split())}


def main():
    d = BIN.read_bytes()
    sources = {"asserts": from_asserts(d), "cmd": from_cmd_lists(), "itron": from_itron(), "known": KNOWN}
    syms = {}
    for name, src in sources.items():  # later sources win: hand-verified names last
        print(f"{name}: {len(src)}")
        syms.update(src)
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
    assert len(lines) >= 2000, len(lines)


if __name__ == "__main__":
    main()
