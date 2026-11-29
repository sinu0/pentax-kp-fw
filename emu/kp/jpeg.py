"""JPEG stream helpers for the tests (the codec model itself is qemu/hw/misc/kp-stub-jpeg.c)."""
import struct


def header(stream):
    """(width, height, sampling) from the frame header of a JPEG stream; None when there is none.
    sampling is '4:2:0', '4:2:2', '4:4:4', or None for other subsampling."""
    at = 2
    while at + 4 <= len(stream) and stream[at] == 0xFF:
        marker, length = stream[at + 1], int.from_bytes(stream[at + 2:at + 4], "big")
        if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):  # SOFn
            height, width, parts = struct.unpack_from(">HHB", stream, at + 5)
            factors = [stream[at + 11 + 3 * i] for i in range(parts)]
            sampling = {(0x22, 0x11, 0x11): "4:2:0", (0x21, 0x11, 0x11): "4:2:2", (0x11, 0x11, 0x11): "4:4:4"}.get(tuple(factors))
            return width, height, sampling
        at += 2 + length
    return None
