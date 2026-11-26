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
SLOTS = {"doom": 0x48000000, "hello": 0x48800000, "menu": 0x48A00000, "lvhist": 0x48B00000, "patcher": 0x48C00000, "agent": 0x48D00000, "usbconn": 0x48E00000, "userbox": 0x49000000, "starfwhm": 0x49100000, "tonecurve": 0x49200000, "finefocus": 0x49300000, "fxhold": 0x49400000, "staraf": 0x49500000, "afhv": 0x49600000, "astro3": 0x49700000, "gradnd": 0x49800000, "astroproc": 0x49900000, "lvtrack": 0x49A00000, "focstack": 0x49B00000}  # loader: 0x48F00000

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


def build_ram_loader(load_addr: int = 0x48F00000) -> Path:
    """Build zero-flash RAM loader linked at 0x48F00000 (launched via C:\\script\\startup.ttl)."""
    obj = DIR / "loader_ram.o"
    ld = DIR / "loader_ram.ld"
    elf = DIR / "loader_ram.elf"
    out = DIR / "loader_ram.bin"
    ld.write_text(f"""ENTRY(kphb_ram_entry)
SECTIONS {{
    . = 0x{load_addr:08x};
    .text : {{ *(.text.entry) *(.text*) }}
    .rodata : ALIGN(4) {{ *(.rodata*) }}
    /* -fno-zero-initialized-in-bss: statics are file bytes, nothing clears memory after SYS_rcftb */
    .data : ALIGN(4) {{ *(.data*) *(.bss*) *(COMMON) }}
    /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }}
}}
""")
    run(["clang", *CFLAGS_COMMON, "-marm", "-DKPHB_RAM_LOADER", "-fno-zero-initialized-in-bss", "-c", str(DIR / "loader.c"), "-o", str(obj)])
    run(["ld.lld", "-T", str(ld), str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(out)])
    # Pad to a 4 KiB multiple so FileSystemService::Read performs whole-sector SDHCI DMA without tail memcpy
    raw = out.read_bytes()
    assert len(raw) <= 0x4000, f"loader_ram.bin is {len(raw)} B: startup.ttl loads 0x4000 (SYS_rcftb)"
    pad = (-len(raw)) % 4096
    if pad:
        out.write_bytes(raw + b"\x00" * pad)
    for p in (obj, ld, elf):
        p.unlink(missing_ok=True)
    print(f"built {out.name}: {out.stat().st_size} bytes (load=0x{load_addr:08x}, raw={len(raw)})")
    return out


def pack_kphb(raw_bin: bytes, load_addr: int, entry: int, bss_size: int = 0,
              flags: int = 0, stack_size: int = 65536) -> bytes:
    hdr = struct.pack("<8I", KPHB_MAGIC, KPHB_API_VER, load_addr, len(raw_bin),
                      bss_size, entry, flags, stack_size)
    return hdr + raw_bin


def build_app(name: str, sources: list[Path], load_addr: int = 0x48000000,
              flags: int = 0, stack_size: int = 65536, extra_cflags=()) -> Path:
    objs = []
    for src in sources:
        obj = src.with_suffix(".o")
        run(["clang", *CFLAGS_COMMON, "-mthumb", *extra_cflags, "-c", str(src), "-o", str(obj)])
        objs.append(obj)
    ld = DIR / f"{name}.ld"
    ld.write_text(f"""ENTRY(app_main)
SECTIONS {{
    . = 0x{load_addr:08x};
    .text : {{ *(.text.entry) *(.text*) }}
    .rodata : ALIGN(4) {{ *(.rodata*) }}
    .data : ALIGN(4) {{ *(.data*) }}
    __bss_start = ALIGN(4);
    .bss : ALIGN(4) {{ *(.bss*) *(COMMON) }}
    __bss_end = ALIGN(4);
    /DISCARD/ : {{ *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }}
}}
""")
    elf = DIR / f"{name}.elf"
    raw = DIR / f"{name}.raw"
    out = DIR / f"{name}.kphb"
    run(["ld.lld", "-T", str(ld), *map(str, objs), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(raw)])
    # Extract entry symbol and bss size from ELF via llvm-nm / readelf
    nm = run(["llvm-nm", str(elf)]).stdout.splitlines()
    syms = {}
    for line in nm:
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    entry = syms["app_main"] | 1  # Thumb entry
    bss_size = syms["__bss_end"] - syms["__bss_start"]
    out.write_bytes(pack_kphb(raw.read_bytes(), load_addr, entry, bss_size, flags, stack_size))
    for p in (*objs, ld, elf, raw):
        p.unlink(missing_ok=True)
    print(f"built {out.name}: {out.stat().st_size} bytes (load=0x{load_addr:08x}, entry=0x{entry:08x}, bss={bss_size})")
    return out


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
    if (DIR / "finefocus.c").exists():
        build_app("finefocus", [DIR / "finefocus.c"], SLOTS["finefocus"], stack_size=16384)
    if (DIR / "fxhold.c").exists():
        build_app("fxhold", [DIR / "fxhold.c"], SLOTS["fxhold"], stack_size=8192)
    if (DIR / "staraf.c").exists():
        build_app("staraf", [DIR / "staraf.c"], SLOTS["staraf"], stack_size=16384)
    if (DIR / "afhv.c").exists():
        build_app("afhv", [DIR / "afhv.c"], SLOTS["afhv"], stack_size=8192)
    if (DIR / "astro3.c").exists():
        build_app("astro3", [DIR / "astro3.c"], SLOTS["astro3"], stack_size=16384)
    if (DIR / "gradnd.c").exists():
        build_app("gradnd", [DIR / "gradnd.c"], SLOTS["gradnd"], stack_size=16384)
    if (DIR / "astroproc.c").exists():
        build_app("astroproc", [DIR / "astroproc.c"], SLOTS["astroproc"], stack_size=16384)
    if (DIR / "lvtrack.c").exists():
        build_app("lvtrack", [DIR / "lvtrack.c"], SLOTS["lvtrack"], stack_size=16384)
    if (DIR / "focstack.c").exists():
        build_app("focstack", [DIR / "focstack.c"], SLOTS["focstack"], stack_size=8192)
