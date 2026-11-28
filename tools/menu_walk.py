"""Walk the stock MENU in QEMU and screendump every page and line:
`TMPDIR=ext/tmp .venv/bin/python tools/menu_walk.py OUTDIR [max_pages] [sub] [movie]` (stock fw, no mods).
Plain: OK is never pressed. `sub`: on each line that shows the `>` arrow (and is not in NO_OK) press OK once, record the
sub-screen's mode ids and screenshot (pNN_dK_sub.png), then back out with MENU (nothing is changed in it). `movie`: the
movie lever is held (movie standby, GUI mode 3) before MENU.
MENU opens the first page with the focus on the tab header; `right` goes to the next page/tab, `down` walks the lines
(greyed lines are skipped) and back to the header. Prints `pNN[_dK] key [mode ids] highlighted-row-y`; PNGs are
pNN.png (header) and pNN_dK.png (line K highlighted, its full name shown); NN = page - 1. Stops when the first page comes round again."""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from emu.targets.qemu import QEMU, Session  # noqa: E402

BLUE = (38, 74, 184)   # the highlighted line's bar
# (page 1..17, line) never opened: they format, reset, run a mechanism or may confirm something (lines count selectable ones)
NO_OK = {(12, 1), (12, 6), (13, 1), (13, 2), (13, 3), (13, 6), (13, 7), (17, 4)}


def arrows(q, png, y):
    """(`<` shown, `>` shown): triangles (non-bar pixels at x 494..509 / 688..703) in the middle of the highlighted bar.
    `>` alone opens a sub-screen; `<` and `>` is an inline value (left/right change it, OK does nothing)."""
    w, h, px, _ = q.screendump(png)
    step = len(px) // (w * h)
    return tuple(sum(tuple(px[((y + 24) * w + x) * step:((y + 24) * w + x) * step + 3]) != BLUE for x in r) > 6
                 for r in (range(494, 510), range(688, 704)))


def bar_y(q, png):
    w, h, px, _ = q.screendump(png)
    step = len(px) // (w * h)
    for y in range(52, 420):
        if tuple(px[(y * w + 20) * step:(y * w + 20) * step + 3]) == BLUE:
            return y
    return None


def main(out, pages=30, *flags):
    out = Path(out); out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kp-menu-") as td:
        sd = Path(td) / "sd"; sd.mkdir()
        with Session(sdcard=sd, lens="kaf") as q:
            assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
            q.run(1800, turbo=True)
            if "movie" in flags:
                q.hold("movie")
                assert q.wait(r"New Mode Id 3$", 20_000), q.text()[-1500:]
                q.run(2000)

            def key(k, tag):
                at = len(q.log)
                q.press(k, 150); q.run(700)
                ids = re.findall(r"New Mode Id (\d+)", "\n".join(l for _, l in q.log[at:]))
                y = bar_y(q, out / f"{tag}.png")
                print(tag, k, ids, y, flush=True)
                return ids, y
            first = key("menu", "p00")[0]
            for r in range(int(pages)):   # r = page - 1; page 1 is open already
                if r and key("right", f"p{r:02d}")[0] == first:
                    break
                for d in range(1, 12):
                    y = key("down", f"p{r:02d}_d{d}")[1]
                    if y is None:
                        break
                    left, right = arrows(q, out / f"p{r:02d}_d{d}.png", y)
                    print(f"p{r:02d}_d{d} arrows", "<" * left + ">" * right, flush=True)
                    if "sub" in flags and right and not left:
                        if (r + 1, d) in NO_OK:
                            print(f"p{r:02d}_d{d} arrow, skipped", flush=True)
                            continue
                        key("ok", f"p{r:02d}_d{d}_sub")
                        key("menu", f"p{r:02d}_d{d}_back")
                        if bar_y(q, out / "tmp.png") is None:   # MENU went back to the header: down to the line again
                            for _ in range(d):
                                key("down", "tmp")

if __name__ == "__main__":
    main(*sys.argv[1:])
