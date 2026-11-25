"""Movie bitrate x1.5: 1080p30 ★★★ 21 -> 31.5, ★★ 14 -> 21, ★ 8 -> 12 Mbit/s (docs/bitrate.md).

Clips get shorter in proportion, because the 4 GB file cap stays: 1080p30 ★★★ ends at 12:00.
Whether the encoder sustains the rate can only be seen on the camera. For another factor copy
this file and change FACTOR; x2 is the last that fits the encoder's 16-bit fields.
"""
from emu.armenc import movw
from emu.targets import bitrate

FACTOR = 1.5
U16 = 0xFFFF  # every layer below GetMaxBitRate stores kbit/s in 16 bits


def apply(fw):
    for addr, (base, cond) in bitrate.BASE_MOVW.items():  # movw<cond> r4, #base
        fw.patch(addr, movw(4, base, cond), movw(4, round(base * FACTOR), cond))


def verify(emu):
    rates = bitrate.rates(bitrate.make_emu(emu=emu))  # the firmware's GetTargetBitRate / GetMaxBitRate
    want = [round(base * FACTOR) for base in (21000, 14000, 8000)]
    assert [rates[q, 1, 30] for q in (0, 1, 2)] == [
        (want[0], want[0] * 10 // 9), (want[1], want[1] * 13 // 10), (want[2], want[2] * 2)], rates
    assert max(peak for _, peak in rates.values()) <= U16, "a max bitrate wraps in the 16-bit fields"
    assert bitrate.encoder_block(emu, 0, 1, 2) == (want[0] * 10 // 9, want[0])  # what reaches the codec, 1080p30 ★★★
