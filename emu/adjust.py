"""The camera's own factory calibration on drive E:, from a Developers Menu 2 `CAMERA=>SD` backup (docs/soc.md).

`firmware_root(backup)` returns a firmware directory like `unpacked/` (main.bin and res/, the rest linked) whose
res/E holds the backup's adjustment files instead of the blank templates of the update package. QEMU takes
it as its root (`-kernel ROOT/main.bin`). The directory is a cache in ext/adjust, one per backup
version and root: the backup is per-camera data and never goes into the repository.

The split is the firmware's own `DSP ADJ DAT SD=>CAMERA` (FUN_405e9cdc): it reads all of `C:\\KBnnn.ADJ` and writes
each slice below to its file (the planes and SwExPixl only when the file is that long). `CPU ADJ DAT SD=>CAMERA`
(FUN_405e77f8) writes KBnnnCPU.ADJ to CpuAdj.bin + TestAdj.bin, the same bytes as KBnnn.ADJ at 0x18000, so it is not
read here. The Wi-Fi restore (FUN_405e74e0) copies KBnnnWiF.DAT whole to E:\\WifiInfo.bin.
"""
import hashlib
import os
import shutil
from pathlib import Path

from emu.core import ROOT

BACKUP = ROOT / "camera-backup"
RESTORE = [  # (E: file, offset in KBnnn.ADJ, size), in FUN_405e9cdc's order
    ("Adjust.bin", 0x0, 0x10), ("Manufact.bin", 0x10, 0x20), ("HwVer.bin", 0x30, 0x20), ("OpeChk.bin", 0x50, 0x20),
    ("VSubAdj.bin", 0xF0, 0x20), ("CcdPhase.bin", 0x110, 0x40), ("CcdPulse.bin", 0x150, 0x40),
    ("LcdAdj.bin", 0x190, 0x20), ("CcdGain.bin", 0x1B0, 0x40), ("AwbGain.bin", 0x1F0, 0x80), ("Color.bin", 0x270, 0x180),
    ("SerialNo.bin", 0x3F0, 0x20), ("ManuProc.bin", 0x410, 0x400), ("VideoAmp.bin", 0x810, 0x20),
    ("Barcode.bin", 0x830, 0x40), ("Sw1Pixl.bin", 0x870, 0x3000), ("VShading.bin", 0x3870, 0x900),
    ("VShadin2.bin", 0x4170, 0x900), ("SenInfo.bin", 0x4A70, 0x40), ("ActOb.bin", 0x4AB0, 0x40),
    ("Sw2Pixl.bin", 0x4AF0, 0x840), ("DustCali.bin", 0x5330, 0xCE50), ("BlockCtl.bin", 0x12180, 0x280),
    ("WLan.bin", 0x12400, 0x20), ("Audio.bin", 0x12420, 0x20), ("AeSensor.bin", 0x12440, 0x5E0),
    ("BmpLevel.bin", 0x12A20, 0x100), ("SenBlDmy.bin", 0x12B20, 0x40), ("HShading.bin", 0x12B60, 0x40),
    ("HShadin2.bin", 0x12BA0, 0x40), ("DarkCurr.bin", 0x12BE0, 0x40), ("SenBlBas.bin", 0x12C20, 0x80),
    ("CpuAdj.bin", 0x18000, 0x3800), ("TestAdj.bin", 0x1B800, 0x800), ("SwSerial.bin", 0x1C000, 0x2000),
    *((f"Hw{i}Pixl.bin", 0x10000 * (i + 1), 0x10000) for i in range(1, 5)),
    *((f"Sw{i}Pixl.bin", 0x10000 * (i + 7), 0x10000) for i in range(3, 18)),
    *((f"Plane{i}.bin", 0x4D9FD4 + 0xF0000 * (i - 1), 0xF0000) for i in range(1, 10)),
    ("SwExPixl.bin", 0xD49FD4, 0xB71B08),
]
# shortcut: two parts of the restore are left out: B:\Mode.bin (0x70, 0x80 bytes, the CAMERA_MODE record: camera
# settings, not calibration) and flash record 0x70 (0x1E000, 0x2000 bytes, written into the NAND store, not a file).
# Add them when a test needs the camera's own mode or that record (none does: docs/soc.md "AE and AWB with and without").


def adj_file(backup):
    """KBnnn.ADJ in the backup directory, or None."""
    found = sorted(p for p in Path(backup).glob("KB*.ADJ") if p.stem[2:].isdigit())
    return found[0] if found else None


def build_e(backup, template, out):
    """res/E from the template directory with the backup's slices written over it (names keep the template's case)."""
    shutil.copytree(template, out)
    names = {p.name.lower(): p for p in out.iterdir()}
    data = adj_file(backup).read_bytes()
    for name, off, size in RESTORE:
        if off + size <= len(data):
            names.get(name.lower(), out / name).write_bytes(data[off:off + size])
    wifi = sorted(Path(backup).glob("KB*WiF.DAT"))
    if wifi:
        names.get("wifiinfo.bin", out / "WifiInfo.bin").write_bytes(wifi[0].read_bytes())


def firmware_root(backup, root=ROOT / "unpacked", cache=ROOT / "ext/adjust"):
    """A firmware directory with the backup's E: (see the module doc); `root` itself when backup is None."""
    if not backup:
        return Path(root)
    adj = adj_file(backup)
    if not adj:
        raise SystemExit(f"no KBnnn.ADJ in {backup} (a Developers Menu 2 CAMERA=>SD backup)")
    root = Path(root).resolve()
    stamp = f"{adj.resolve()} {adj.stat().st_mtime_ns} {root}"
    # shortcut: one directory per (backup, root) pair, never removed (22 MB each). Prune by age if they pile up.
    out = Path(cache) / hashlib.sha1(stamp.encode()).hexdigest()[:12]
    if out.is_dir():
        return out
    new = out.with_name(f"{out.name}.{os.getpid()}")
    shutil.rmtree(new, ignore_errors=True)
    (new / "res").mkdir(parents=True)
    for p in root.iterdir():
        if p.name != "res":
            (new / p.name).symlink_to(p)
    for p in (root / "res").iterdir():
        if p.name != "E":
            (new / "res" / p.name).symlink_to(p)
    build_e(backup, root / "res/E", new / "res/E")
    (new / "stamp").write_text(stamp)
    try:
        new.rename(out)
    except OSError:  # another launcher built it at the same time
        shutil.rmtree(new)
    return out
