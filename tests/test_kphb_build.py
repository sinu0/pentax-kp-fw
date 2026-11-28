"""mods/assets/kphb/build.py: an app whose relocation table has an odd offset (a pointer in a packed struct) fails
at build time, as loader.c load_kphb would refuse it on the camera; an aligned one builds. Skips without clang."""
import shutil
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
print("ok")
