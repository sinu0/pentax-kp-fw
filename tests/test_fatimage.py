"""emu/kp/fatimage.py: the card image of a directory with more root files than one directory cluster holds (16) gives
every file back through mtools. Skips without mcopy. Run: .venv/bin/python -I tests/test_fatimage.py"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.kp import fatimage  # noqa: E402

if not shutil.which("mcopy"):
    print("skip: needs mcopy")
    sys.exit(0)
for count in (0, 1, 16, 17, 32, 40):   # empty, one cluster, full clusters, a chain of 2 and 3
    with tempfile.TemporaryDirectory(prefix="kp-fat-") as td:
        card, back, img = Path(td) / "card", Path(td) / "back", Path(td) / "part.img"
        card.mkdir(), back.mkdir()
        for i in range(count):
            (card / f"FILE{i}.BIN").write_bytes(bytes([i]) * (i * 211))   # 0 B to 17 clusters
        img.write_bytes(fatimage.build(card)[fatimage.START * fatimage.SECTOR:])
        if count:
            subprocess.run(["mcopy", "-i", str(img), "::*", str(back)], check=True)
        read = lambda d: {p.name: p.read_bytes() for p in d.iterdir()}  # noqa: E731
        assert read(back) == read(card), count
print("fatimage ok: 0..40 root files read back equal")
