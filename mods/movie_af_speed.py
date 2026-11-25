"""Movie AF search speed cap 800 -> 1250 pulses/s for every lens but the D FA 28-105 (docs/af.md, proposal 1).

The cap is a period in us per pulse: the movie table 0x40aaa73c for four listed DC lenses, and a
`movw r5, #1250` default for every other lens (SDM and unlisted). The D FA 28-105 row (2000 us,
500 pulses/s) stays: Pentax set it slower on purpose. Expect more motor noise and overshoot.
"""
import struct

from emu.armenc import AL, movw
from emu.targets import af

PERIOD = af.MOVIE_PERIOD_PATCH  # 800 us per pulse = 1250 pulses/s
ROWS = {  # fastest-period field of a MOVIE_TABLE row: old period in us
    0x40AAA740: 999,   # 8 209 DA 16-85 DC
    0x40AAA750: 1250,  # 8 215 DA 18-135 DC
    0x40AAA758: 1250,  # 8 199 DA 18-50 DC RE
    0x40AAA760: 1250,  # 8 198 DA 18-50 DC RE
}  # 0x40aaa748, 8 61 D FA 28-105 DC (2000 us), is left alone
RAISED = [(8, 209), (8, 215), (8, 199), (8, 198), (8, 999)]  # (8, 999): a lens in no table, takes the default


def apply(fw):
    for addr, old in ROWS.items():
        fw.patch(addr, struct.pack("<H", old), struct.pack("<H", PERIOD))
    for addr in af.MOVIE_DEFAULTS:
        fw.patch(addr, movw(5, 1250, AL), movw(5, PERIOD, AL))


def verify(emu):
    speeds = af.lens_speeds(emu)  # the firmware's ContrastAfLensInfo getters
    assert [speeds[lens][2] for lens in RAISED] == [1_000_000 // PERIOD] * len(RAISED), speeds
    assert speeds[8, 61][2:] == (500, 333), "the D FA 28-105 row must keep its cap"
    now = af.search_speed(emu, 48, 30.0, limits=speeds[8, 215], movie=1)[0]  # ContrastAfService, f/2.8 30 fps
    assert now == 1_000_000 // PERIOD, now
    print(f"    movie search cap: DA 18-135 at f/2.8 {now} pulses/s, unlisted lens {speeds[8, 999][2]}, "
          f"D FA 28-105 kept at {speeds[8, 61][2]}")
