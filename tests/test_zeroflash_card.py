"""tools/zeroflash_sd.py: the launcher card's APPS.INI lists every app whose file is on the card, and leaves out only Doom
when there is no DOOM1.WAD. Needs no firmware."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools import zeroflash_sd as z  # noqa: E402

NAMES = [a[0] for a in z.APPS]
with tempfile.TemporaryDirectory(prefix="kp-card-") as td:
    wad = Path(td) / "doom1.wad"
    z.DOOM_WAD = wad
    for with_wad in (False, True):
        if with_wad:
            wad.write_bytes(b"IWAD")
        sd = Path(td) / f"sd{with_wad:d}"
        z.prepare_sd(sd, "launcher")
        ini = (sd / "KPHB/APPS.INI").read_bytes().decode()
        assert re.findall(r"^\[(.+)\]\r$", ini, re.M) == [n for n in NAMES if with_wad or n != "Doom"], (with_wad, ini)
        bins = {Path(b.replace("\\", "/")).stem for b in re.findall(r"^bin=(.+)\r$", ini, re.M)}
        assert bins == {p.stem for p in (sd / "KPHB/APPS").glob("*.KPH")}, (with_wad, bins)
print("ok")
