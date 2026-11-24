"""Icon export: Icon.bin -> indexed PNGs, checked against the firmware's own code.

  kpemu.py icon <id> --out FILE.png [--theme N] [--check]
  kpemu.py icon all  --out DIR      [--theme N] [--check]     DIR/NNNN.png + DIR/contact.png

The pixels come from the pure-Python codec in tools/icons.py. `--check` then runs the firmware in the
emulator and compares: IconDecoder::IconDecode (zero-RLE, cache placement; the hardware Huffman stage is
replaced by the Python model), the palette built by ScreenControl, the encoder (byte-identical streams)
and a rebuild of Icon.bin from the PNGs just written. Format and palette: docs/icons.md.
"""
import argparse
from pathlib import Path

from emu import png
from emu.core import Emu
from tools import icons

ICON_DECODE = 0x4099CE0C        # IconDecoder::IconDecode(this, id) -> address of the decoded pixels
HUFFMAN_DECODE = 0x4099CC1C     # (this, src, dst, srcLen, [sp] = pixel count, [sp+4] = 0); RAW codec hardware
SCREEN_INIT = 0x4072B0C8        # ScreenControl init: loads the base palette into this+0x1c0 (RGBA) / +0x5c0 (YCbCr)
CHANGE_PALETTE = 0x4072BAF0     # ScreenControl::ChangeColorPallet(this, theme)
SCREEN_INIT_CALLS = (0x407405E0, 0x404C6B0C, 0x40740E74, 0x40734410,  # task, alarm, event flags, mutexes
                     0x406C28A8, 0x406BED24)                          # LCD / HDMI controller init
ALWAYS_CHECKED = (1, 2, 3, 10, 58, 463, 1239)  # large, plain, padded, last


def native_decoder(emu, index, icon_bin):
    """Fake IconDecoder (layout: docs/emu-plan.md section 3); returns decode(id) -> (address offset, pixels)."""
    this = emu.alloc(0x28 + 8 * len(index))
    cache = emu.alloc(index[-1].cache_offset + index[-1].decoded_size)
    emu.w32(this + 0x10, emu.alloc(icons.STREAM_MAX))  # zero-RLE output
    emu.w32(this + 0x14, emu.alloc(icons.STREAM_MAX))  # Huffman output
    emu.w32(this + 0x18, cache)
    emu.write(this + 0x20, b"\x01")                    # "Icon.bin is loaded"
    emu.w32(this + 0x24, emu.alloc(len(icon_bin), icon_bin))

    def huffman(emu):
        src, dst, src_len, count = (emu.arg(i) for i in (1, 2, 3, 4))
        emu.write(dst, icons.huffman_decode(emu.read(src, src_len), count))
        return 1
    emu.stub(HUFFMAN_DECODE, huffman)

    def decode(icon_id):
        entry = index[icon_id]
        addr = emu.call(ICON_DECODE, this, icon_id)
        return addr - cache, emu.read(addr, entry.width * entry.height)
    return decode


def native_palette(emu, theme):
    """The RGBA table ScreenControl holds after init and a theme change."""
    for addr in SCREEN_INIT_CALLS:
        emu.stub(addr)
    this = emu.alloc(0x1000)
    emu.call(SCREEN_INIT, this)
    emu.call(CHANGE_PALETTE, this, theme)
    table = emu.read(this + 0x1C0, 0x400)
    return [tuple(table[i:i + 4]) for i in range(0, 0x400, 4)]


def check(ids, paths, main_bin, icon_bin, theme):
    index = icons.read_index(main_bin)
    emu = Emu()
    decode = native_decoder(emu, index, icon_bin)
    failed = []

    def report(what, bad):
        print(("ok  " if not bad else "FAIL") + f" {what}" + (f": {sorted(bad)[:20]}" if bad else ""))
        failed.extend(bad)

    reference = {i: icons.decode(icons.slot(index, icon_bin, i), index[i]) for i in ids}
    report(f"firmware IconDecode equals the Python decoder for {len(ids)} icons",
           [i for i in ids if decode(i) != (index[i].cache_offset, reference[i])])
    report("encoder reproduces the original streams byte for byte",
           [i for i in ids if icons.encode(reference[i]) != (icons.slot(index, icon_bin, i), index[i].stream_len)])
    native = native_palette(emu, theme)
    report(f"palette (theme {theme}) equals the table built by the firmware",
           [i for i, colour in enumerate(icons.palette(main_bin, theme)) if i and colour != native[i]])
    from_png = {i: icons.png_indices(path, main_bin, theme)[2] for i, path in paths.items()}
    report("PNGs read back as the decoded pixels", [i for i in paths if from_png[i] != reference[i]])
    new_bin, table = icons.build(main_bin, icon_bin, from_png)
    report("Icon.bin and index table rebuilt from the PNGs are identical to the originals",
           [] if new_bin == icon_bin and table == main_bin[icons.INDEX_TABLE:][:len(table)] else ["build"])
    return not failed


def main(argv):
    ap = argparse.ArgumentParser(prog="kpemu.py icon", description="Export UI icons from Icon.bin as indexed PNGs.")
    ap.add_argument("id", help=f"icon id 1..{icons.ICON_COUNT}, or 'all'")
    ap.add_argument("--out", type=Path, required=True, help="PNG file, or a directory for 'all'")
    ap.add_argument("--theme", type=int, default=0, help="display colour 0..11 for the palette (default 0)")
    ap.add_argument("--check", action="store_true", help="verify against the firmware in the emulator")
    opts = ap.parse_args(argv)
    main_bin, icon_bin = icons.load()

    if opts.id == "all":
        opts.out.mkdir(parents=True, exist_ok=True)
        paths = {i: opts.out / f"{i:04d}.png" for i in range(1, icons.ICON_COUNT + 1)}
    elif opts.id.isdigit() and 1 <= int(opts.id) <= icons.ICON_COUNT:
        paths = {int(opts.id): opts.out}
    else:
        ap.error(f"id must be 1..{icons.ICON_COUNT} or 'all'")
    sheet = [(i, *icons.export(path, main_bin, icon_bin, i, opts.theme)) for i, path in paths.items()]
    if opts.id == "all":
        png.write(opts.out / "contact.png", *icons.contact_sheet(sheet, icons.palette(main_bin, opts.theme)))
        print(f"{len(paths)} icons in {opts.out}, overview: {opts.out / 'contact.png'}")
    else:
        print(f"icon {sheet[0][0]}: {sheet[0][1]}x{sheet[0][2]} -> {opts.out}")
    if opts.check:
        return 0 if check(sorted({*paths, *ALWAYS_CHECKED}), paths, main_bin, icon_bin, opts.theme) else 1
    return 0
