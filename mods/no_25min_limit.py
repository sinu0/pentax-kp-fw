"""Lift the 25-minute clip limit; the 4 GB file cap still ends every clip (docs/bitrate.md).

Both 1500 s literals (clip budget and the per-GOP runtime check) become 0x7FFFFFFF, about 5.96 h
(0xFFFFFFFF overflows `add r0, r0, r1, lsr #1` at 0x408e73d8 in FUN_408e72e8).
The cap may also protect the body from heat; the thermal stop has not been located.
"""
import struct

from emu.targets import bitrate

OLD, NEW = struct.pack("<I", bitrate.TIME_LIMIT), struct.pack("<I", bitrate.TIME_LIMIT_PATCHED)


def apply(fw):
    for addr in bitrate.TIME_LIMIT_LITERALS:
        fw.patch(addr, OLD, NEW)


def verify(emu):
    bitrate.make_emu(emu=emu)
    limits = bitrate.limits(emu, bitrate.labels(emu)["fps"])  # {(quality, size, fps): (bytes/GOP, seconds, stopped)}
    assert limits[2, 3, 0][1] > 1500, "480p24 ★ still ends at 25:00"  # the mode with the lowest bitrate
    assert not any(stopped for *_, stopped in limits.values()), "the runtime check still stops a clip at 25:00"
