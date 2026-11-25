"""Stage 4 read-only dump + Stage 6 KPHB homebrew loader (hook at 0x404aa268, cave at 0x40ff0000)."""
import struct
from pathlib import Path

HOOK_ADDR = 0x404AA268
ORIG_HOOK = struct.pack("<I", 0xEB00DD40)  # bl #0x404e1770
CAVE_ADDR = 0x40FF0000
LOADER_BIN = Path(__file__).resolve().parent / "assets/kphb/loader.bin"


def _arm_bl(src: int, dst: int) -> bytes:
    off = (dst - (src + 8)) >> 2
    assert -(1 << 23) <= off < (1 << 23), f"BL out of range: 0x{src:08x} -> 0x{dst:08x}"
    return struct.pack("<I", 0xEB000000 | (off & 0x00FFFFFF))


def apply(fw):
    blob = LOADER_BIN.read_bytes()
    assert 0 < len(blob) <= 0x8000, f"loader.bin unexpected size: {len(blob)}"
    fw.patch(HOOK_ADDR, ORIG_HOOK, _arm_bl(HOOK_ADDR, CAVE_ADDR))
    fw.patch(CAVE_ADDR, bytes(len(blob)), blob)


def verify(emu):
    # Check hook instruction jumps to CAVE_ADDR and loader code is in place
    assert emu.read(HOOK_ADDR, 4) == _arm_bl(HOOK_ADDR, CAVE_ADDR)
    blob = LOADER_BIN.read_bytes()
    assert emu.read(CAVE_ADDR, len(blob)) == blob
    # Verify kphb_boot_hook calls original 0x404e1770 and returns cleanly when no files exist
    # (stub 0x404e1770 -> 0 and GetFileService -> 0 so level-1 verify checks control flow)
    called = []
    emu.stub(0x404E1770, lambda e: (called.append((e.arg(0), e.arg(1))), 0)[1])
    emu.stub(0x4073F0C0, ret=0)  # GetFileService() -> NULL (no SD card in L1)
    emu.call(CAVE_ADDR, 0x1111, 0x0, 0x3333, 0x4444)
    assert called == [(0x1111, 0x0)], f"original hook not called: {called}"
