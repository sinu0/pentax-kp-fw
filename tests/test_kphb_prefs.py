"""mods/assets/kphb/kphb_prefs.h, the settings the launcher offers for the apps, on the host: every value and default against the
code of the app that reads it, the INI lines (a user's own lines stay, a changed key goes to the end), and that the texts of the
launcher and of the boxes fit the screen. Needs a C compiler for the INI part."""
import ctypes
import re
import shutil
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.zeroflash_sd import APPS  # noqa: E402

KPHB = ROOT / "mods/assets/kphb"
CC = shutil.which("clang") or shutil.which("cc")
SRC = """#include "kphb_prefs.h"
int files(void) { return PREF_N_FILES; }
const char *text(int f, int r, int what) {
    const pref_t *p = &PREF_FILES[f].rows[r];
    const char *const t[] = {PREF_FILES[f].path, p->key, p->label, p->def, p->values, p->names};
    return r < (int)PREFS_ROWS ? t[what] : 0;
}
int put(char *buf, const char *key, const char *v, uint32_t n) { return pref_put(buf, key, v, n); }
int value(char *buf, const char *key, char *out) {
    uint32_t n = 0;
    const char *v = pref_value(buf, key, &n);
    for (uint32_t i = 0; v && i < n; i++) out[i] = v[i];
    out[v ? n : 0] = 0;
    return v != 0;
}
int find(const char *list, const char *s, uint32_t n) { return pref_index(list, s, n); }
"""


def rows(lib):
    for f in range(lib.files()):
        for r in range(6):
            t = [lib.text(f, r, k) for k in range(6)]
            if t[1]:
                yield [x.decode() if x else None for x in t]


def table(lib):
    seen = set()
    for path, key, label, default, values, names in rows(lib):
        name = path.split("\\")[-1].split(".")[0]
        code = (KPHB / f"{name.lower()}.c").read_text()
        vals = values.split("|")
        shown = (names or values).split("|")
        assert (name, key) not in seen, (name, key)
        seen.add((name, key))
        assert default in vals and len(set(vals)) == len(vals) == len(shown), (name, key)
        assert len(label) <= 20 and max(map(len, shown)) <= 18, (name, label, shown)
        if name == "FXHOLD":
            assert all(f'str_eq(eq, "{v}")' in code for v in vals), (name, key)
            continue
        lo, hi, dflt = re.search(rf'ini\(buf, "{key}", (-?\d+), ([\w()]+|\(int32_t\)MAX_SHOTS), (-?\d+)\)', code).groups()
        hi = 99 if "MAX_SHOTS" in hi else int(hi)
        assert dflt == default, (name, key, dflt, default)
        # the default may lie outside the range: 0 = automatic
        assert all(int(lo) <= int(v) <= hi or v == default for v in vals), (name, key, vals)
        assert f"KPHB\\\\{name}.INI" in code and "static char buf[1024];" in code, name
    assert len(seen) == 19, len(seen)


def ini(lib):
    def put(text, key, v):
        buf = ctypes.create_string_buffer(text.encode(), 1024)
        ok = lib.put(buf, key.encode(), v.encode(), len(v))
        out = ctypes.create_string_buffer(1024)
        if ok:
            assert lib.value(buf, key.encode(), out) and out.value.decode() == v
        return ok, buf.value.decode()
    assert put("", "sens", "7") == (1, "sens=7\r\n")
    assert put("# mine\r\nsens=5\r\nshots=3\r\n", "sens", "7") == (1, "# mine\r\nshots=3\r\nsens=7\r\n")
    assert put("sens=1\nshots=3", "sens", "7") == (1, "shots=3\r\nsens=7\r\n")          # Unix lines, no end of line
    assert put("sens=1\r\nx=2\r\nsens=3\r\n", "sens", "7") == (1, "x=2\r\nsens=7\r\n")   # twice
    assert put("#sens=1\r\nsenses=2\r\n", "sens", "7") == (1, "#sens=1\r\nsenses=2\r\nsens=7\r\n")
    # a preset wins over the setting_id of a hand-made file: fxhold.c takes the last line
    assert put("preset=hdr\r\nsetting_id=0x10\r\nhold_val=1\r\n", "preset", "zebra")[1].endswith("hold_val=1\r\npreset=zebra\r\n")
    big = "x" * 1015
    assert put(big, "sens", "7") == (0, big)                                             # no room: nothing changed
    for n in range(1000, 1024):
        ok, text = put("y" * n, "sens", "7")
        assert len(text) < 1024 and text.startswith("y" * n) and (not ok or text.endswith("\r\nsens=7\r\n"))
    out = ctypes.create_string_buffer(64)
    assert lib.value(ctypes.create_string_buffer(b"a=1\r\nkey=raw \r\n"), b"key", out) and out.value == b"raw"
    assert not lib.value(ctypes.create_string_buffer(b"a=1\r\n"), b"key", out)
    assert [lib.find(b"1|10|100", v, len(v)) for v in (b"1", b"10", b"100", b"0", b"1000", b"")] == [0, 1, 2, -1, -1, -1]


def texts():
    """Three lines of 43 in the launcher (menu.c draw_desc); 32 characters a line in a box, 24 in the one of Time-lapse."""
    menu = (KPHB / "menu.c").read_text()
    table = menu[menu.index("MOD_HELP[] = {"):]
    descs = [a[5] for a in APPS] + re.findall(r'\{"\w+",\n +"([^"]+)"\}', table[:table.index("\n};")])
    assert len(descs) == len(APPS) + 16, len(descs)
    for d in descs:
        assert len(textwrap.wrap(d, 43)) <= 3, d
    for t in re.findall(r'draw_keys\((.*)\);', menu):
        assert all(len(s) <= 43 for s in re.findall(r'"([^"]*)"', t)), t
    for t in re.findall(r'why = "([^"]+)"|NOT_M\[\] = "([^"]+)"', (KPHB / "timelaps.c").read_text()):
        assert len("".join(t)) <= 24, t
    lens = (KPHB / "kphb_lens.h").read_text()
    says = re.findall(r'"([^"]+)"', lens[lens.index('? "ready"'):])
    for app in ("motion", "focstack", "staraf", "astro3", "lvtrack", "starfwhm", "livend"):
        code = (KPHB / f"{app}.c").read_text()
        says += re.findall(r'(?:why|why_out) = "([^"]+)"|return "([^"]+)"|(?:HOW|KEYS_TEXT|HINT) +"([^"]+)"', code)
        says += re.findall(r'hud_(?:show|paint)\([^;]*?"([^"]+)"[^;]*?(?:"([^"]+)")?[^;"]*\);', code)
    for t in says:
        assert len("".join(t)) <= 32 or len(t) > 1 and max(map(len, t)) <= 32, t


def main():
    texts()
    if not CC:
        print("prefs: texts ok; the rest needs a C compiler")
        return
    with tempfile.TemporaryDirectory(prefix="kphb-prefs-") as td:
        src, so = Path(td) / "p.c", Path(td) / "p.so"
        src.write_text(SRC)
        subprocess.run([CC, "-shared", "-fPIC", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{KPHB}", str(src), "-o", str(so)], check=True)
        lib = ctypes.CDLL(str(so))
        lib.text.restype = ctypes.c_char_p
        table(lib)
        ini(lib)
    print("prefs ok: values and defaults as in the apps, INI lines, texts fit")


if __name__ == "__main__":
    main()
