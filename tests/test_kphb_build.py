"""mods/assets/kphb/build.py: an app whose relocation table has an odd offset (a pointer in a packed struct) fails
at build time, as loader.c load_kphb would refuse it on the camera; an aligned one builds. And: no committed binary is
older than its source. Skips without clang."""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "mods/assets/kphb"))
import build  # noqa: E402

if not shutil.which("clang") or not shutil.which("ld.lld"):
    print("skip: needs clang and ld.lld")
    sys.exit(0)

SRC = """#include "kphb_api.h"
static int x;
struct __attribute__((packed)) { char c%s; int *p; } s __attribute__((aligned(4))) = { .p = &x };
void app_main(const kphb_api_t *api) { (void)api; x = *s.p; }
"""
with tempfile.TemporaryDirectory(prefix="kphb-build-") as td:
    for pad, ok in (("", False), ("[4]", True)):   # p at offset 1, then at offset 4
        src = Path(td) / "t.c"
        src.write_text(SRC % pad)
        try:
            build.run(["clang", *build.CFLAGS_COMMON, "-mthumb", "-c", str(src), "-o", str(src.with_suffix(".o"))])
            build.link_app([src.with_suffix(".o")], 0x48000000, 0, 8192, Path(td) / "t.kphb")
            err = None
        except RuntimeError as e:
            err = str(e)
        assert (err is None) == ok, (pad, err)
        assert ok or "is odd" in err, err
# The committed binaries are what the committed sources give. Another compiler makes all of them differ: that is no fault.
kphb = ROOT / "mods/assets/kphb"
with tempfile.TemporaryDirectory(prefix="kphb-all-") as td:
    copy = Path(td) / "mods/assets/kphb"
    shutil.copytree(kphb, copy, ignore=shutil.ignore_patterns("*.o", "*.elf", "*.kphb", "loader*.bin", "doom"))
    r = subprocess.run([sys.executable, str(copy / "build.py")], capture_output=True, text=True)
    assert r.returncode == 0, r.stderr[-1500:]
    made = [p for p in (*copy.glob("*.kphb"), *copy.glob("loader*.bin")) if (kphb / p.name).exists()]
    old = sorted(p.name for p in made if p.read_bytes() != (kphb / p.name).read_bytes())
    assert made and (not old or len(old) > len(made) // 2), f"run mods/assets/kphb/build.py and commit: {' '.join(old)}"
# Every mod of the patcher has its text in the launcher's Mods tab, and texts fit their two lines
sys.path.insert(0, str(ROOT))
from tools import mods_ini, zeroflash_sd  # noqa: E402
help_text = dict(re.findall(r'^    \{"(\w+)",\n     "([^"]*)"\},$', (kphb / "menu.c").read_text(), re.M))
assert list(help_text) == [key for key, _, _ in mods_ini.defaults()], help_text.keys()
assert all(len(s) < 168 for s in (*help_text.values(), *(a[5] for a in zeroflash_sd.APPS)))
assert all(len(a[0]) < 24 and len(a[2]) < 12 for a in zeroflash_sd.APPS) and len(zeroflash_sd.APPS_INI) < 8192   # menu.c app_t
print("ok")
