"""The runtime mods of C:\\KPHB\\MODS.INI as the menu offers them on its tabs (menu.c MODS[]), with the line the tab writes
for a mod's default value, and the OK lines of PATCHER.LOG. Used by tools/kp_e2e.py (KP) and tests/test_qemu_mods_each.py."""
import json
import re
from pathlib import Path

MENU_C = Path(__file__).resolve().parents[1] / "mods/assets/kphb/menu.c"
PATCHES = Path(__file__).resolve().parent / "mods_patches.json"


def defaults():
    """[(key, label, MODS.INI line for the default value)] in menu order."""
    src = MENU_C.read_text()
    choices = {m.group(1): re.findall(r'"([^"]*)"', m.group(2))
               for m in re.finditer(r"static const char \*const (\w+)\[\]\s*=\s*\{([^}]*)\}", src)}
    table = src[src.index("static const mod_def_t MODS[]"):]
    table = table[:table.index("};")]
    out = []
    for m in re.finditer(r'\{"(\w+)",\s*"([^"]+)",\s*(-?\d+),\s*(-?\d+),\s*(\d+),\s*(-?\d+),\s*(\w+),\s*(\d)\}', table):
        key, label, lo, _hi, _step, dflt, ch, is_text = m.groups()
        val = choices[ch][int(dflt) - int(lo)] if is_text == "1" and ch != "0" else dflt
        out.append((key, label, f"{key}={val}"))
    return out


def patch_lines(log):
    """(tag, address, size, old value, new value) for each OK line of PATCHER.LOG: 32-bit words log hex, 16-bit ones
    decimal."""
    out = []
    for m in re.finditer(r"^OK  (\S+) @0x([0-9a-f]{8}) (\S+) -> (\S+)", log, re.M):
        tag, va, old, new = m.group(1), int(m.group(2), 16), m.group(3), m.group(4)
        out.append((tag, va, 4, int(old, 16), int(new, 16)) if new.startswith("0x") else (tag, va, 2, int(old), int(new)))
    return out


def live():
    """[(key, label, MODS.INI line, patches)] for the default value of each mod, patches as patch_lines() gives them,
    from PATCHES (written by tests/test_qemu_mods_each.py --save from a QEMU boot with that mod alone)."""
    table = json.loads(PATCHES.read_text())
    return [(k, label, line, [tuple(p) for p in table[k]["patches"]]) for k, label, line in defaults()
            if table.get(k, {}).get("line") == line]
