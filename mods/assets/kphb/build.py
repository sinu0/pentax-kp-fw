#!/usr/bin/env python3
"""Build KPHB loader stub and homebrew apps with clang + ld.lld (ARMv7-A Cortex-A9)."""
import struct
import subprocess
import sys
from pathlib import Path

DIR = Path(__file__).resolve().parent
KPHB_MAGIC = 0x4248504B
KPHB_API_VER = 2
# One fixed address per app: the A9 I-cache is not invalidated between apps, so a slot never changes code in a boot
SLOTS = {"doom": 0x48000000, "hello": 0x48800000, "menu": 0x48A00000, "lvhist": 0x48B00000, "patcher": 0x48C00000, "agent": 0x48D00000, "usbconn": 0x48E00000, "userbox": 0x49000000, "starfwhm": 0x49100000, "tonecurve": 0x49200000, "fxhold": 0x49400000, "staraf": 0x49500000, "afhv": 0x49600000, "astro3": 0x49700000, "gradnd": 0x49800000, "astroproc": 0x49900000, "lvtrack": 0x49A00000, "focstack": 0x49B00000, "mjpeg": 0x49C00000, "fwlog": 0x49300000, "snap": 0x49D00000, "motion": 0x49E00000, "startrail": 0x49F00000, "timelaps": 0x4A000000, "livend": 0x4A100000}  # loader: 0x48F00000

CFLAGS_COMMON = [
    "--target=armv7a-none-eabi",
    "-mcpu=cortex-a9",
    "-mfpu=vfpv3-d16",
    "-mfloat-abi=soft",
    "-Os",
    "-ffreestanding",
    "-nostdlib",
    "-fno-builtin",
    "-fno-stack-protector",
    "-fno-asynchronous-unwind-tables",
    "-Wall",
    "-Wextra",
    f"-I{DIR}",
]


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError(f"command failed ({r.returncode}): {' '.join(cmd)}\n{r.stderr}")
    return r


def build_loader() -> Path:
    obj = DIR / "loader.o"
    elf = DIR / "loader.elf"
    out = DIR / "loader.bin"
    run(["clang", *CFLAGS_COMMON, "-marm", "-c", str(DIR / "loader.c"), "-o", str(obj)])
    run(["ld.lld", "-T", str(DIR / "loader.ld"), str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(out)])
    obj.unlink(missing_ok=True)
    elf.unlink(missing_ok=True)
    print(f"built {out.name}: {out.stat().st_size} bytes")
    return out


def build_ram_loader(load_addr: int = 0x48F00000, defs=(), out: Path | None = None) -> Path:
    """Build zero-flash RAM loader linked at 0x48F00000 (launched via C:\\script\\startup.ttl)."""
    obj = DIR / "loader_ram.o"
    out = out or DIR / "loader_ram.bin"   # defs/out: test variants (tests/test_qemu_kphb_slots.py)
    # -fno-zero-initialized-in-bss: statics are file bytes, nothing clears memory after SYS_rcftb. The relocation
    # table follows the image at __kphb_end: the loader copies itself into a pool block with it (loader.c).
    script = """ENTRY(kphb_ram_entry)
SECTIONS {
    . = @BASE@;
    __kphb_start = .;
    .text : { *(.text.entry) *(.text*) }
    .rodata : ALIGN(4) { *(.rodata*) }
    .data : ALIGN(4) { *(.data*) *(.bss*) *(COMMON) }
    __kphb_end = ALIGN(4);
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }
}
"""
    run(["clang", *CFLAGS_COMMON, "-mthumb", "-DKPHB_RAM_LOADER", *defs, "-fno-zero-initialized-in-bss", "-c", str(DIR / "loader.c"), "-o", str(obj)])
    try:
        img, syms, relocs = link_image("loader_ram", [obj], script, load_addr)
    finally:
        obj.unlink(missing_ok=True)
    img += b"\x00" * (syms["__kphb_end"] - load_addr - len(img))
    assert len(img) == syms["__kphb_end"] - load_addr, "the relocation table must start at __kphb_end"
    raw = img + struct.pack(f"<{1 + len(relocs)}I", len(relocs), *relocs)
    # Pad to a 4 KiB multiple so FileSystemService::Read performs whole-sector SDHCI DMA without tail memcpy.
    # `SYS_rcftb ... 0x4000` reads at most 0x4000 - 0x30 B (FUN_4073e0cc); a longer file takes a Data Abort in the
    # Script task (the "file too big" Log in FUN_4073dd20 prints its size as %s), so the padded file must fit 0x3FD0.
    padded = raw + b"\x00" * ((-len(raw)) % 4096)
    assert len(padded) <= 0x3FD0, f"loader_ram.bin is {len(padded)} B ({len(raw)} before padding): SYS_rcftb loads at most 0x3FD0 B (startup.ttl)"
    out.write_bytes(padded)
    print(f"built {out.name}: {out.stat().st_size} bytes (load=0x{load_addr:08x}, raw={len(raw)}, relocs={len(relocs)})")
    return out


def pack_kphb(raw_bin: bytes, load_addr: int, entry: int, bss_size: int = 0,
              flags: int = 0, stack_size: int = 65536, relocs: list[int] | None = None) -> bytes:
    """Header + image; with `relocs` the KPHB_FLAG_RELOC flag and, after the image, the count and the entries."""
    tail = b""
    if relocs is not None:
        flags |= KPHB_FLAG_RELOC
        tail = struct.pack(f"<{1 + len(relocs)}I", len(relocs), *relocs)
    hdr = struct.pack("<8I", KPHB_MAGIC, KPHB_API_VER, load_addr, len(raw_bin),
                      bss_size, entry, flags, stack_size)
    return hdr + raw_bin + tail


# Relocatable images (KPHB_FLAG_RELOC): the loader puts the image into a block of the firmware's memory pool, since
# the pool also hands out the fixed slots above (the KP's movie buffers overwrote MENU at 0x48A00000). It moves the
# image by a multiple of 64 KB, so only absolute words and MOVT high halves change; MOVW low halves stay. One entry
# per place: offset in the image | kind << 30.
KPHB_FLAG_RELOC = 1 << 1
REL_ABS32, REL_THM_MOVT, REL_ARM_MOVT = 0, 1, 2
REL_KIND = {"R_ARM_ABS32": REL_ABS32, "R_ARM_THM_MOVT_ABS": REL_THM_MOVT, "R_ARM_MOVT_ABS": REL_ARM_MOVT}
REL_SAME = {"R_ARM_THM_MOVW_ABS_NC", "R_ARM_MOVW_ABS_NC", "R_ARM_THM_CALL", "R_ARM_THM_JUMP24", "R_ARM_THM_JUMP19",
            "R_ARM_THM_JUMP11", "R_ARM_THM_JUMP8", "R_ARM_CALL", "R_ARM_JUMP24", "R_ARM_REL32", "R_ARM_PREL31",
            "R_ARM_THM_PC8", "R_ARM_THM_PC12", "R_ARM_THM_ALU_PREL_11_0", "R_ARM_V4BX", "R_ARM_NONE"}
VERIFY_SHIFT = 0x01230000   # the second link for the self-check: 64 KB multiple, carries into the MOVT halves


def relocate(img: bytearray, relocs: list[int], delta: int) -> None:
    """What the loader does (loader.c kphb_relocate): move the image by `delta` (a multiple of 0x10000)."""
    assert delta % 0x10000 == 0
    hi = (delta >> 16) & 0xFFFF
    for e in relocs:
        off, kind = e & 0x3FFFFFFF, e >> 30
        if kind == REL_ABS32:
            w = int.from_bytes(img[off:off + 4], "little")
            img[off:off + 4] = ((w + delta) & 0xFFFFFFFF).to_bytes(4, "little")
        elif kind == REL_THM_MOVT:
            h0, h1 = struct.unpack_from("<HH", img, off)
            imm = ((h0 & 0xF) << 12) | (((h0 >> 10) & 1) << 11) | (((h1 >> 12) & 7) << 8) | (h1 & 0xFF)
            imm = (imm + hi) & 0xFFFF
            h0 = (h0 & ~0x040F) | (imm >> 12) | (((imm >> 11) & 1) << 10)
            h1 = (h1 & ~0x70FF) | (((imm >> 8) & 7) << 12) | (imm & 0xFF)
            struct.pack_into("<HH", img, off, h0, h1)
        else:
            w = int.from_bytes(img[off:off + 4], "little")
            imm = (((w >> 16) & 0xF) << 12) | (w & 0xFFF)
            imm = (imm + hi) & 0xFFFF
            w = (w & ~0x000F0FFF) | ((imm >> 12) << 16) | (imm & 0xFFF)
            img[off:off + 4] = w.to_bytes(4, "little")


def link_relocs(elf: Path, base: int, size: int) -> list[int]:
    """Relocation entries for the loaded image of an ELF linked with --emit-relocs."""
    out = []
    for line in run(["llvm-readelf", "-r", "--wide", str(elf)]).stdout.splitlines():
        f = line.split()
        if len(f) < 3 or not f[2].startswith("R_ARM_"):
            continue
        va, kind = int(f[0], 16), f[2]
        if not base <= va < base + size:
            continue   # debug sections, .bss
        if kind in REL_SAME:
            continue
        if kind not in REL_KIND:
            raise RuntimeError(f"{elf.name}: relocation {kind} at {va:#x} cannot be moved by the loader")
        if va % 2 or va + 4 > base + size:   # loader.c load_kphb refuses such a table
            raise RuntimeError(f"{elf.name}: relocation {kind} at {va:#x} is odd or runs past the image")
        out.append((va - base) | REL_KIND[kind] << 30)
    return sorted(out)


def link_image(name: str, objs: list[Path], ld_script: str, base: int, extra=()) -> tuple[bytes, dict, list[int]]:
    """Link at `base` and check the relocation table: the image linked VERIFY_SHIFT higher must equal the image
    moved by the table. Returns (raw image, symbols, relocations)."""
    def link(at):
        ld = DIR / f"{name}.{at:08x}.ld"
        elf = DIR / f"{name}.{at:08x}.elf"
        raw = DIR / f"{name}.{at:08x}.raw"
        ld.write_text(ld_script.replace("@BASE@", f"0x{at:08x}"))
        try:
            run(["ld.lld", *extra, "--emit-relocs", "-T", str(ld), *map(str, objs), "-o", str(elf)])
            run(["llvm-objcopy", "-O", "binary", str(elf), str(raw)])
            syms = {}
            for line in run(["llvm-nm", str(elf)]).stdout.splitlines():
                parts = line.split()
                if len(parts) == 3:
                    syms[parts[2]] = int(parts[0], 16)
            img = raw.read_bytes()
            return img, syms, link_relocs(elf, at, len(img))
        finally:
            for p in (ld, elf, raw):
                p.unlink(missing_ok=True)
    img, syms, relocs = link(base)
    moved, _, _ = link(base + VERIFY_SHIFT)
    check = bytearray(img)
    relocate(check, relocs, VERIFY_SHIFT)
    if bytes(check) != moved:
        bad = next(i for i in range(len(moved)) if check[i] != moved[i])
        raise RuntimeError(f"{name}: relocation table misses the word at {base + bad:#x}")
    return img, syms, relocs


def build_app(name: str, sources: list[Path], load_addr: int = 0x48000000,
              flags: int = 0, stack_size: int = 65536, extra_cflags=()) -> Path:
    objs = []
    for src in sources:
        obj = src.with_suffix(".o")
        run(["clang", *CFLAGS_COMMON, "-mthumb", *extra_cflags, "-c", str(src), "-o", str(obj)])
        objs.append(obj)
    out = DIR / f"{name}.kphb"
    try:
        link_app(objs, load_addr, flags, stack_size, out)
    finally:
        for p in objs:
            p.unlink(missing_ok=True)
    return out


APP_LD = """ENTRY(app_main)
SECTIONS {
    . = @BASE@;
    .text : { *(.text.entry) *(.text*) }
    .rodata : ALIGN(4) { *(.rodata*) }
    .data : ALIGN(4) { *(.data*) }
    __bss_start = ALIGN(4);
    .bss : ALIGN(4) { *(.bss*) *(COMMON) }
    __bss_end = ALIGN(4);
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }
}
"""


def link_app(objs: list[Path], load_addr: int, flags: int, stack_size: int, out: Path, extra=()) -> None:
    """Link a relocatable .kphb app (Thumb entry app_main, linked at `load_addr`, a multiple of 64 KB)."""
    assert load_addr % 0x10000 == 0
    img, syms, relocs = link_image(out.stem, objs, APP_LD, load_addr, extra)
    entry = syms["app_main"] | 1  # Thumb entry
    bss_size = syms["__bss_end"] - syms["__bss_start"]
    out.write_bytes(pack_kphb(img, load_addr, entry, bss_size, flags, stack_size, relocs))
    print(f"built {out.name}: {out.stat().st_size} bytes (link=0x{load_addr:08x}, entry=0x{entry:08x}, "
          f"bss={bss_size}, relocs={len(relocs)})")


if __name__ == "__main__":
    build_loader()
    build_ram_loader()
    if (DIR / "hello.c").exists():
        build_app("hello", [DIR / "hello.c"], SLOTS["hello"])
    if (DIR / "patcher.c").exists():
        build_app("patcher", [DIR / "patcher.c"], SLOTS["patcher"], flags=1)
    if (DIR / "menu.c").exists():
        build_app("menu", [DIR / "menu.c"], SLOTS["menu"], stack_size=32768)
    if (DIR / "agent.c").exists():
        build_app("agent", [DIR / "agent.c"], SLOTS["agent"], stack_size=32768)
    if (DIR / "usbconn.c").exists():
        build_app("usbconn", [DIR / "usbconn.c"], SLOTS["usbconn"], stack_size=8192)
    if (DIR / "lvhist.c").exists():
        build_app("lvhist", [DIR / "lvhist.c"], SLOTS["lvhist"], stack_size=16384)
    if (DIR / "userbox.c").exists():
        build_app("userbox", [DIR / "userbox.c"], SLOTS["userbox"], stack_size=16384)
    if (DIR / "starfwhm.c").exists():
        build_app("starfwhm", [DIR / "starfwhm.c"], SLOTS["starfwhm"], stack_size=16384)
    if (DIR / "tonecurve.c").exists():
        build_app("tonecurve", [DIR / "tonecurve.c"], SLOTS["tonecurve"], stack_size=16384)
    if (DIR / "fxhold.c").exists():
        build_app("fxhold", [DIR / "fxhold.c"], SLOTS["fxhold"], stack_size=8192)
    if (DIR / "staraf.c").exists():
        build_app("staraf", [DIR / "staraf.c"], SLOTS["staraf"], stack_size=16384)
    if (DIR / "afhv.c").exists():
        build_app("afhv", [DIR / "afhv.c"], SLOTS["afhv"], stack_size=8192)
    if (DIR / "astro3.c").exists():
        build_app("astro3", [DIR / "astro3.c"], SLOTS["astro3"], stack_size=16384)
    if (DIR / "gradnd.c").exists():   # -O2 for the DNG apps: 10 % less time in the lossless JPEG loops
        build_app("gradnd", [DIR / "gradnd.c"], SLOTS["gradnd"], stack_size=16384, extra_cflags=("-O2",))
    if (DIR / "astroproc.c").exists():
        build_app("astroproc", [DIR / "astroproc.c"], SLOTS["astroproc"], stack_size=16384)
    if (DIR / "lvtrack.c").exists():
        build_app("lvtrack", [DIR / "lvtrack.c"], SLOTS["lvtrack"], stack_size=16384)
    if (DIR / "focstack.c").exists():
        build_app("focstack", [DIR / "focstack.c"], SLOTS["focstack"], stack_size=16384)
    if (DIR / "mjpeg.c").exists():
        build_app("mjpeg", [DIR / "mjpeg.c"], SLOTS["mjpeg"], stack_size=16384)
    if (DIR / "fwlog.c").exists():
        build_app("fwlog", [DIR / "fwlog.c"], SLOTS["fwlog"])
    if (DIR / "snap.c").exists():
        build_app("snap", [DIR / "snap.c"], SLOTS["snap"], stack_size=16384)
    if (DIR / "motion.c").exists():
        build_app("motion", [DIR / "motion.c"], SLOTS["motion"])
    if (DIR / "startrail.c").exists():
        build_app("startrail", [DIR / "startrail.c"], SLOTS["startrail"], stack_size=16384, extra_cflags=("-O2",))
    if (DIR / "timelaps.c").exists():
        build_app("timelaps", [DIR / "timelaps.c"], SLOTS["timelaps"], stack_size=16384)
    if (DIR / "livend.c").exists():   # -O2: a pass over 9 million samples per frame
        build_app("livend", [DIR / "livend.c"], SLOTS["livend"], stack_size=16384, extra_cflags=("-O2",))
