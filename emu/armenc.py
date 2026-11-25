"""ARM instruction encoders shared by emulator targets and mods. Only what is used so far."""
import struct

AL, EQ = 0xE, 0x0  # condition codes


def movw(rd, imm, cond=AL) -> bytes:
    """`movw<cond> rd, #imm` as the 4 little-endian bytes found in main.bin."""
    if not 0 <= imm <= 0xFFFF:
        raise ValueError(f"movw immediate {imm} does not fit 16 bits")
    return struct.pack("<I", cond << 28 | 0x03000000 | (imm >> 12) << 16 | rd << 12 | imm & 0xFFF)
