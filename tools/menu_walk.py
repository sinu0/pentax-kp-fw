"""Walk the stock MENU in QEMU and screendump every page and line:
`TMPDIR=ext/tmp .venv/bin/python tools/menu_walk.py OUTDIR [max_pages]` (stock fw, no mods, OK is never pressed).
MENU opens the first page with the focus on the tab header; `right` goes to the next page/tab, `down` walks the lines
(greyed lines are skipped) and back to the header. Prints `pNN[_dK] key [mode ids] highlighted-row-y`; PNGs are
pNN.png (header) and pNN_dK.png (line K highlighted, its full name shown). Stops when the first page comes round again."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402

BLUE = (38, 74, 184)   # the highlighted line's bar


def bar_y(q, png):
    w, h, px, _ = q.screendump(png)
    step = len(px) // (w * h)
    for y in range(52, 420):
        if tuple(px[(y * w + 20) * step:(y * w + 20) * step + 3]) == BLUE:
            return y
    return None


def main(out, pages=30):
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kp-menu-") as td:
        sd = Path(td) / "sd"; sd.mkdir()
        with Session(sdcard=sd, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1800, turbo=True)

            def key(k, tag):
                at = len(q.log)
                q.press(k, 150); q.run(700)
                ids = re.findall(r"New Mode Id (\d+)", "\n".join(l for _, l in q.log[at:]))
                y = bar_y(q, out / f"{tag}.png")
                print(tag, k, ids, y, flush=True)
                return ids, y
            first = key("menu", "p00")[0]
            for r in range(1, int(pages)):
                ids, _ = key("right", f"p{r:02d}")
                if ids == first:
                    break
                for d in range(1, 12):
                    if key("down", f"p{r:02d}_d{d}")[1] is None:
                        break

if __name__ == "__main__":
    main(*sys.argv[1:3])
