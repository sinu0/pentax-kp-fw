#!/usr/bin/env python3
r"""Pentax KP firmware mods: declarative mods -> rebuilt update file -> checks in the emulator.

  kpmod.py list
  kpmod.py build MOD [MOD...] --out NEWFW    also writes the manifest NEWFW.txt
  kpmod.py verify NEWFW                      re-runs every check on a built file, using NEWFW.txt

A mod is mods/<name>.py with a docstring, `apply(fw)` and an optional `verify(emu)`.
How to write one, what the checks prove and how to flash: docs/mods.md.
Nothing here touches the camera. Run it as `.venv/bin/python -I tools/kpmod.py ...`.
"""
import argparse
import contextlib
import hashlib
import importlib
import io
import shutil
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))  # -I keeps the repo root off sys.path

from emu.core import LOAD_BASE, Emu  # noqa: E402
from emu.targets import icon as icon_target  # noqa: E402
from tools import icons, kpemu, pfw  # noqa: E402

if not __debug__:
    raise SystemExit("run without -O: every check here is an assert")

BASE_FW = ROOT / "download/fwdc232b.bin"
# fw 1.31: every address in the mods and in tools/icons.py is for this file only
BASE_SHA256 = "6c3cb0301b4d06b315f39c934d7b0b1dd963e1960861bb3a628008fb69734bb3"
MODS = ROOT / "mods"
ICON_BIN = "A:\\Icon\\Icon.bin"
JPEG_MAX = 0x22E6B  # JpegDecoder's file buffer (u32 at 0x40d96aa0), shared by the five A:\Jpeg files
HEADER_MAY_CHANGE = {pfw.H_MAIN_PACKED, pfw.H_MAIN_PSUM, pfw.H_LOADER_SUM}  # follow the main stream


class ModError(Exception):
    """A mod cannot be applied; the message names the mod."""


def quiet(fn, *args):
    """Run fn without its progress output."""
    with contextlib.redirect_stdout(io.StringIO()):
        return fn(*args)


def records(lines, kind):
    """Manifest lines of one kind, split into fields (without the kind)."""
    return [line.split()[1:] for line in lines if line.split()[:1] == [kind]]


def load(name):
    try:
        return importlib.import_module(f"mods.{name}")
    except ModuleNotFoundError as e:
        if e.name != f"mods.{name}":
            raise
        raise ModError(f"no mod {name!r} (mods/{name}.py); see `kpmod.py list`") from None


class Firmware:
    """An unpacked firmware. `apply(fw)` uses patch/icon/resource; `verify(emu)` reads `emu.fw.main` and `read`."""

    def __init__(self, root: Path):
        self.root = root
        self.main = bytearray((root / "main.bin").read_bytes())
        self.names = (root / "res.txt").read_text().split()
        self.mod = None   # the mod being applied
        self.log = []     # manifest lines: mod, patch, icon, resource
        self._icons = {}  # id -> (PNG path, mod)

    def read(self, name) -> bytes:
        """One resource, e.g. read("A:\\Jpeg\\StartUp.jpg")."""
        return pfw._res_path(self.root, name).read_bytes()

    def patch(self, addr, old: bytes, new: bytes):
        """Replace `old` with `new` at virtual address `addr` of main.bin; fails unless `old` is what is there."""
        old, new, off = bytes(old), bytes(new), addr - LOAD_BASE
        if not new or len(old) != len(new):
            raise ModError(f"{self.mod}: patch at 0x{addr:08x} needs old and new of the same, non-zero length")
        if not 0 <= off <= len(self.main) - len(new):
            raise ModError(f"{self.mod}: 0x{addr:08x} is outside main.bin")
        for other_addr, n, other in records(self.log, "patch"):
            if addr < int(other_addr, 16) + int(n) and int(other_addr, 16) < addr + len(new):
                raise ModError(f"{self.mod} patches 0x{addr:08x}+{len(new)}, which overlaps "
                               f"{other}'s patch at {other_addr}+{n}")
        have = bytes(self.main[off:off + len(old)])
        if have != old:
            raise ModError(f"{self.mod}: 0x{addr:08x} holds {have[:16].hex(' ')}, the mod expects "
                           f"{old[:16].hex(' ')} (written for another firmware version?)")
        self.main[off:off + len(new)] = new
        self.log.append(f"patch 0x{addr:08x} {len(new)} {self.mod}")

    def icon(self, icon_id, png):
        """Replace one UI icon with a PNG of the same size (docs/icons.md); Icon.bin is rebuilt once at the end."""
        if not 1 <= icon_id <= icons.ICON_COUNT:
            raise ModError(f"{self.mod}: icon ids are 1..{icons.ICON_COUNT}, not {icon_id}")
        if icon_id in self._icons:
            raise ModError(f"{self.mod} and {self._icons[icon_id][1]} both replace icon {icon_id}")
        self._icons[icon_id] = (Path(png), self.mod)
        self.log.append(f"icon {icon_id} {self.mod}")

    def resource(self, name, data):
        """Replace an A:\\ resource with a file (path) or bytes."""
        if not isinstance(data, (bytes, bytearray)):
            data = Path(data).read_bytes()
        if name not in self.names:
            raise ModError(f"{self.mod}: no resource {name}; the names are in res.txt of an unpacked firmware")
        if not name.startswith("A:\\"):
            raise ModError(f"{self.mod}: {name}: the user update only writes A:\\ files (docs/fw-format.md)")
        for other_name, _, _, other in records(self.log, "resource"):
            if other_name == name:
                raise ModError(f"{self.mod} and {other} both replace {name}")
        old = len(self.read(name))
        # shortcut: a loader's buffer is known only for Icon.bin and A:\Jpeg; other files may not grow
        # until their loader is read (then add the limit here)
        limit = icons.ICON_BIN_MAX if name == ICON_BIN else JPEG_MAX if name.startswith("A:\\Jpeg\\") else old
        if len(data) > limit:
            raise ModError(f"{self.mod}: {name} is {len(data)} bytes, the limit is {limit} (docs/mods.md)")
        pfw._res_path(self.root, name).write_bytes(data)
        self.log.append(f"resource {name} {old} {len(data)} {self.mod}")

    def finish(self):
        """Rebuild Icon.bin and its index table from the collected PNGs, then write main.bin."""
        if self._icons:
            main, icon_bin = bytes(self.main), self.read(ICON_BIN)
            index, table_at, new = icons.read_index(main), icons.INDEX_TABLE, {}
            for icon_id, (png, mod) in self._icons.items():
                entry = index[icon_id]
                original = icons.decode(icons.slot(index, icon_bin, icon_id), entry)
                w, h, new[icon_id], inexact = icons.png_indices(png, main, original=original)
                if (w, h) != (entry.width, entry.height):
                    raise ModError(f"{mod}: {png} is {w}x{h}, icon {icon_id} must stay {entry.width}x{entry.height}")
                if inexact:
                    print(f"note: {mod}: icon {icon_id}: {inexact} pixels are not palette colours, used the nearest")
            new_bin, table = icons.build(main, icon_bin, new)  # ValueError if it outgrows the firmware's buffer
            self.mod = "icons"
            self.resource(ICON_BIN, new_bin)
            if table != main[table_at:table_at + len(table)]:
                self.patch(LOAD_BASE + table_at, main[table_at:table_at + len(table)], table)
        grown = sum(int(new) - int(old) for _, old, new, _ in records(self.log, "resource"))
        if grown > 0:
            self.log.append(f"note A:\\ files grow by {grown} bytes in total; the free space on the camera's "
                            "A: drive is not known (docs/mods.md)")
        (self.root / "main.bin").write_bytes(self.main)


def unpack_base(tmp: Path) -> Path:
    data = BASE_FW.read_bytes()
    if hashlib.sha256(data).hexdigest() != BASE_SHA256:
        raise ModError(f"{BASE_FW} is not firmware 1.31 (sha256 differs); the mods are written for 1.31")
    quiet(pfw.unpack, BASE_FW, tmp / "src")
    return tmp / "src"


def check_icons(src: Path, fw: Firmware, replaced: set):
    """Firmware IconDecode on the new main.bin and Icon.bin: icons that were not replaced are unchanged."""
    old_main, old_bin = (src / "main.bin").read_bytes(), pfw._res_path(src, ICON_BIN).read_bytes()
    old_index = icons.read_index(old_main)
    decode = icon_target.native_decoder(Emu(main_bin=fw.root / "main.bin"), icons.read_index(bytes(fw.main)),
                                        fw.read(ICON_BIN))
    bad = [i for i in range(1, icons.ICON_COUNT + 1) if i not in replaced and decode(i) != (
        old_index[i].cache_offset, icons.decode(icons.slot(old_index, old_bin, i), old_index[i]))]
    assert not bad, f"icons that were not replaced decode differently: {bad[:20]}"


def verify(data: bytes, lines: list, src: Path, tmp: Path):
    """Every check on a finished file against its manifest lines; raises on the first failure."""
    new = tmp / "new"
    (tmp / "new.bin").write_bytes(data)
    quiet(pfw.unpack, tmp / "new.bin", new)  # runs pfw.check()
    print("ok  pfw.check: all regions decode, header fields match the data, the updater's rules hold")

    a, b = (src / "main.bin").read_bytes(), (new / "main.bin").read_bytes()
    ranges = [(int(addr, 16) - LOAD_BASE, int(n)) for addr, n, _ in records(lines, "patch")]
    assert len(a) == len(b), "main.bin changed size"
    stray = [i + k for i in range(0, len(a), 4096) if a[i:i + 4096] != b[i:i + 4096]
             for k in range(min(4096, len(a) - i)) if a[i + k] != b[i + k]
             and not any(off <= i + k < off + n for off, n in ranges)]
    assert not stray, f"main.bin differs outside the manifest's patches, first at 0x{LOAD_BASE + stray[0]:08x}"
    assert (src / "subcpu.bin").read_bytes() == (new / "subcpu.bin").read_bytes(), "sub-CPU image changed"
    assert (src / "footer.bin").read_bytes()[:-4] == (new / "footer.bin").read_bytes()[:-4], "footer changed"
    h0, h1 = (src / "header.bin").read_bytes(), (new / "header.bin").read_bytes()
    changed = {o for o in range(0, len(h0), 4) if h0[o:o + 4] != h1[o:o + 4]}
    assert changed <= HEADER_MAY_CHANGE, f"header words changed: {sorted(map(hex, changed))}"
    sizes = {name: int(size) for name, _, size, _ in records(lines, "resource")}
    names = (src / "res.txt").read_text().split()
    assert names == (new / "res.txt").read_text().split(), "resource list changed"
    for name in names:
        blob = pfw._res_path(new, name).read_bytes()
        assert len(blob) == sizes[name] if name in sizes else blob == pfw._res_path(src, name).read_bytes(), \
            f"resource {name} is not what the manifest says"
    print(f"ok  only the manifest's {len(ranges)} patch ranges and {len(sizes)} resources differ from firmware 1.31")

    quiet(kpemu.selftest, [str(new / "main.bin")])
    print("ok  emulator: C runtime init and the core selftest run on the new main.bin")
    fw = Firmware(new)
    if replaced := {int(icon_id) for icon_id, _ in records(lines, "icon")}:
        check_icons(src, fw, replaced)
        print(f"ok  emulator: the {icons.ICON_COUNT - len(replaced)} icons that were not replaced decode as before")
    for (name,) in records(lines, "mod"):
        check = getattr(load(name), "verify", None)
        if check:
            emu = Emu(main_bin=new / "main.bin")  # a fresh one per mod: emulator state leaks between calls
            emu.fw = fw
            check(emu)
        print(f"ok  {name}: verify()" if check else f"--  {name}: has no verify(), its effect is NOT checked")


def manifest_path(out: Path) -> Path:
    return out.with_name(out.name + ".txt")


def build(mods: list, out: Path):
    if out.resolve() == BASE_FW.resolve():
        raise ModError("--out would overwrite the original firmware")
    if len(set(mods)) != len(mods):
        raise ModError("a mod is listed twice")
    start = time.time()
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src = unpack_base(tmp)
        fw = Firmware(shutil.copytree(src, tmp / "work"))
        for name in mods:
            fw.mod = name
            fw.log.append(f"mod {name}")
            load(name).apply(fw)
            print(f"applied {name}")
        fw.finish()
        for line in fw.log:
            if line.split()[0] in ("patch", "resource", "note"):
                print("  " + line)
        print("packing ...")
        data, reused, encoded = pfw.pack(fw.root, BASE_FW)  # reuses unchanged LZ blocks, then pfw.check()
        fw.log.append(f"blocks {reused} reused {encoded} encoded")
        verify(data, fw.log, src, tmp)
    out.write_bytes(data)  # only a file that passed every check is written
    manifest_path(out).write_text("\n".join([
        "# kpmod manifest: what differs from the original firmware. `kpmod.py verify` reads it; docs/mods.md",
        f"sha256 {hashlib.sha256(data).hexdigest()}", f"base {BASE_FW.name} {BASE_SHA256}", *fw.log]) + "\n")
    print(f"{out}: {len(data)} bytes, sha256 {hashlib.sha256(data).hexdigest()[:16]}..., "
          f"built and verified in {time.time() - start:.0f} s. NOT flashed: docs/mods.md, section Flashing")


def verify_file(path: Path):
    lines = manifest_path(path).read_text().splitlines()
    data = path.read_bytes()
    if [hashlib.sha256(data).hexdigest()] != records(lines, "sha256")[0]:
        raise ModError(f"{path} is not the file its manifest describes (sha256 differs)")
    with tempfile.TemporaryDirectory() as tmp:
        verify(data, lines, unpack_base(Path(tmp)), Path(tmp))
    print(f"{path}: every check passed")


def main(argv):
    ap = argparse.ArgumentParser(prog="kpmod.py", description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("list", help="show the mods")
    b = sub.add_parser("build", help="apply mods to firmware 1.31 and write a verified update file")
    b.add_argument("mods", nargs="+", metavar="MOD", help="mod name (or mods/NAME.py), applied in this order")
    b.add_argument("--out", type=Path, required=True, help="new firmware file; the manifest goes to OUT.txt")
    v = sub.add_parser("verify", help="re-run every check on a built file")
    v.add_argument("fw", type=Path)
    opts = ap.parse_args(argv)
    try:
        if opts.cmd == "list":
            for path in sorted(MODS.glob("*.py")):
                print(f"{path.stem:18} {(load(path.stem).__doc__ or '(no docstring)').strip().splitlines()[0]}")
        elif opts.cmd == "build":
            build([Path(m).stem for m in opts.mods], opts.out)
        else:
            verify_file(opts.fw)
    except (ModError, ValueError, OSError) as e:  # failed checks are asserts and keep their traceback
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
