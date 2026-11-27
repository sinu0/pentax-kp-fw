"""emu/adjust.py: a CAMERA=>SD backup split into E: files as the firmware's SD=>CAMERA restore does (a synthetic backup),
then, when camera-backup/ and a QEMU build exist, a boot with the real one shows no red E000 on the status screen."""
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu import adjust, png  # noqa: E402

# the slices tile the file without overlap and end where the firmware's last size check does (0x18BBADC)
spans = sorted((off, off + size) for _, off, size in adjust.RESTORE)
assert all(a[1] <= b[0] for a, b in zip(spans, spans[1:])) and spans[-1][1] == 0x18BBADC

with tempfile.TemporaryDirectory() as tmp:
    backup, template = Path(tmp) / "backup", ROOT / "unpacked/res/E"
    backup.mkdir()
    data = bytes(i * 7 & 0xFF for i in range(0x20000))   # short: the planes and SwExPixl stay templates
    (backup / "KB123.ADJ").write_bytes(data)
    (backup / "KB123CPU.ADJ").write_bytes(b"x" * 0x4000)  # not the main file
    (backup / "KB123WiF.DAT").write_bytes(b"wifi" * 48)
    root = adjust.firmware_root(backup, cache=Path(tmp) / "cache")
    e = root / "res/E"
    assert (e / "Adjust.bin").read_bytes() == data[:0x10]
    assert (e / "WLan.bin").read_bytes() == data[0x12400:0x12420]
    assert (e / "SwSerial.bin").read_bytes() == data[0x1C000:0x1E000]
    assert (e / "WifiInfo.bin").read_bytes() == b"wifi" * 48
    assert (e / "SwExPixl.bin").read_bytes() == (template / "SwExPixl.bin").read_bytes()
    assert sorted(p.name for p in e.iterdir()) == sorted(p.name for p in template.iterdir())
    assert (root / "main.bin").resolve() == (ROOT / "unpacked/main.bin").resolve()
    assert adjust.firmware_root(backup, cache=Path(tmp) / "cache") == root   # cached
    assert adjust.firmware_root(None) == ROOT / "unpacked"
print("ok: synthetic backup")

QEMU = Path(os.environ.get("KP_QEMU", ROOT / "ext/qemu/build/qemu-system-arm"))
if not adjust.adj_file(adjust.BACKUP) or not QEMU.exists():
    print("skip: no camera-backup/KBnnn.ADJ or no QEMU build")
    sys.exit(0)
from emu.targets.qemu import Session  # noqa: E402


def red_e000(path):
    """Red pixels where the status screen prints E000 (bottom left, docs/soc.md)."""
    w, h, pixels, palette = png.read(path)
    px = (lambda i: palette[pixels[i]]) if palette else (lambda i: pixels[4 * i:4 * i + 3])
    return sum(1 for y in range(435, 475) for x in range(60, 180) if (lambda r, g, b: r > 200 and g < 100 and b < 100)(*px(y * w + x)[:3]))


with tempfile.TemporaryDirectory() as tmp:
    reds = []
    os.environ.pop("KP_ADJUST", None)   # None below means the blank templates
    for backup in (None, adjust.BACKUP):
        with Session(adjust=backup) as q:
            assert q.wait(r"New Mode Id 1$", 30_000), q.text()[-1500:]
            q.run(1500, turbo=True)
            q.screendump(Path(tmp) / "s.png")
        reds.append(red_e000(Path(tmp) / "s.png"))
    assert reds[0] > 100 and reds[1] == 0, reds
print("ok: E000 with the blank templates, none with camera-backup")
