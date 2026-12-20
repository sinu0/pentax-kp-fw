"""Tests for tools/kpmod.py and the shipped mods. Run: .venv/bin/python -I tests/test_kpmod.py  (about 1.5 min)"""
import os
import subprocess
import sys
import tempfile
import time
import types
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT), str(ROOT / "tools"), str(ROOT / "tests")]
import pfw  # noqa: E402
from test_pfw import camera_validate  # noqa: E402
from tools import kpmod  # noqa: E402

KPMOD = [sys.executable, "-I", str(ROOT / "tools/kpmod.py")]
NEEDS_KF = {"custom_image_satobi"}  # reads the owner's KF 1.33 image (KP_KF_MAIN); no such data in the repo
MODS = sorted(p.stem for p in kpmod.MODS.glob("*.py") if os.environ.get("KP_KF_MAIN") or p.stem not in NEEDS_KF)


def fails(what, fn, *args):
    try:
        fn(*args)
    except kpmod.ModError as e:
        return what in str(e)
    return False


def test_firmware_rules():
    """fw.patch / fw.resource refuse what would corrupt a firmware; no real firmware needed."""
    with tempfile.TemporaryDirectory() as tmp:
        root, base = Path(tmp), kpmod.LOAD_BASE
        (root / "main.bin").write_bytes(bytes(range(64)))
        (root / "res.txt").write_text("A:\\x.bin\nE:\\cal.bin\nA:\\Jpeg\\a.jpg\n")
        for name in ("A:\\x.bin", "E:\\cal.bin", "A:\\Jpeg\\a.jpg"):
            pfw._res_path(root, name).parent.mkdir(parents=True, exist_ok=True)
            pfw._res_path(root, name).write_bytes(b"1234")
        fw = kpmod.Firmware(root)
        fw.mod = "one"
        assert fails("expects", fw.patch, base + 8, b"\x08\x00", b"zz")      # wrong old bytes
        assert fw.main == bytes(range(64)) and not fw.log                   # ... and nothing was changed
        fw.patch(base + 8, b"\x08\x09\x0a\x0b", b"abcd")
        assert fails("same, non-zero length", fw.patch, base + 20, b"\x14", b"zz")
        assert fails("outside main.bin", fw.patch, base + 62, b"\x3e\x3f\x40", b"zzz")
        fw.mod = "two"
        assert fails("overlaps one's patch", fw.patch, base + 11, b"d\x0c", b"zz")  # shares one byte with "one"
        fw.patch(base + 12, b"\x0c", b"z")                                    # the next byte is free
        assert fails("only writes A:", fw.resource, "E:\\cal.bin", b"1")
        assert fails("no resource", fw.resource, "A:\\new.bin", b"1")
        assert fails("the limit is 4", fw.resource, "A:\\x.bin", b"12345")   # unknown loader: may not grow
        fw.resource("A:\\x.bin", b"123")
        fw.resource("A:\\Jpeg\\a.jpg", bytes(kpmod.JPEG_MAX))                 # known buffer: may grow up to it
        fw.mod = "three"
        assert fails("two both replace", fw.resource, "A:\\x.bin", b"1")
        fw.icon(5, "a.png")
        fw.mod = "four"
        assert fails("three both replace icon 5", fw.icon, 5, "b.png")


def test_wrong_version_mod():
    """A mod whose `old` bytes are not in firmware 1.31 stops the build; no file is written."""
    sys.modules["mods._wrong"] = types.SimpleNamespace(
        __doc__="test", apply=lambda fw: fw.patch(0x409AAA2C, b"\x00\x00\x00\x00", b"\x01\x02\x03\x04"))
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "fw.bin"
        assert fails("_wrong: 0x409aaa2c holds 08 42 05 e3", kpmod.build, ["_wrong"], out)
        assert not out.exists() and not kpmod.manifest_path(out).exists()


def test_build_all_and_alone():
    """Every mod alone and all together: builds, passes pfw.check and every verify(); in parallel."""
    with tempfile.TemporaryDirectory() as tmp:
        sets = {name: [name] for name in MODS} | {"all": MODS}
        outs = {key: Path(tmp) / f"{key}.bin" for key in sets}
        procs = {key: subprocess.Popen([*KPMOD, "build", *mods, "--out", outs[key]], text=True,
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                 for key, mods in sets.items()}
        for key, proc in procs.items():
            log = proc.communicate()[0]
            assert proc.returncode == 0, f"build {key} failed:\n{log}"
            for name in sets[key]:
                assert f"ok  {name}: verify()" in log, f"{key}: no verify() result for {name}:\n{log}"
            data = outs[key].read_bytes()
            pfw.check(data)
            lines = kpmod.manifest_path(outs[key]).read_text().splitlines()
            assert [m for m, in kpmod.records(lines, "mod")] == sets[key]

        main, _ = pfw.decompress(kpmod.BASE_FW.read_bytes(), pfw.CODE_START)
        subcpu, _ = pfw.decompress(data, pfw.SUBCPU_START)
        assert camera_validate(main, data, subcpu), "the camera's own updater check rejects the all-mods file"

        run = subprocess.run([*KPMOD, "verify", outs["all"]], capture_output=True, text=True)
        assert run.returncode == 0 and "every check passed" in run.stdout, run.stdout + run.stderr
        tampered = bytearray(data)
        tampered[0x1000] ^= 1
        outs["all"].write_bytes(tampered)
        run = subprocess.run([*KPMOD, "verify", outs["all"]], capture_output=True, text=True)
        assert run.returncode == 1 and "sha256 differs" in run.stderr, run.stdout + run.stderr


if __name__ == "__main__":
    for name, fn in list(globals().items()):
        if name.startswith("test_"):
            t = time.time()
            fn()
            print(f"ok {name} ({time.time() - t:.1f} s)")
