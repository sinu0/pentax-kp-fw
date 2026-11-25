#!/usr/bin/env python3
"""Build KPHB loader stub and homebrew apps with clang + ld.lld (ARMv7-A Cortex-A9)."""
import struct
import subprocess
import sys
from pathlib import Path

DIR = Path(__file__).resolve().parent
KPHB_MAGIC = 0x4248504B
KPHB_API_VER = 1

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
    if (DIR / "hello.c").exists():
        build_app("hello", [DIR / "hello.c"])
    if (DIR / "patcher.c").exists():
        build_app("patcher", [DIR / "patcher.c"], flags=1)
