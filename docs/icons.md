# UI icons (fw 1.31): format, palette, replacing an icon

All 1239 UI icons live in one resource file, `A:\Icon\Icon.bin` (`unpacked/res/A/Icon/Icon.bin`, 1177619 bytes). The index that describes them is not in that file: it is a table in `main.bin`.

Code: `tools/icons.py` (pure-Python codec and `build`), `emu/targets/icon.py` (export and checks against the firmware), `emu/png.py` (PNG reader and writer).

Addresses are DC-image virtual addresses; the `main.bin` file offset is the address minus 0x40000000.

## Commands

```
.venv/bin/python -I tools/kpemu.py icon all --out unpacked/icons --check   # 0001.png .. 1239.png + contact.png
.venv/bin/python -I tools/kpemu.py icon 2 --out /tmp/2.png [--theme N]     # one icon
.venv/bin/python -I tools/icons.py build MY_PNGS --out OUT_DIR             # new Icon.bin (+ patched main.bin)
```

`contact.png` is a grid of every icon with its id above it, on mid grey so that white, black and half-transparent glyphs all show.

## Index table

At 0x40d90970 (file offset 0xd90970), 1240 entries of 20 bytes, little-endian. Entry 0 is unused and all zero; ids run 1..1239. The only reference to the table is the pointer at 0x4100fd48, read by `IconDecoder`.

| Offset | Type | Field |
|---|---|---|
| +0 | u32 | `offset` of the icon's bytes in Icon.bin |
| +4 | u32 | `streamLen`: length of the Huffman stream, that is, of the bytes *after* zero-RLE expansion |
| +8 | u32 | `decodedSize`: pixels the Huffman stage produces = width × height rounded up to a multiple of 32 |
| +12 | u32 | `cacheOffset`: where the decoded icon goes in the decoder's cache (running sum of `decodedSize`) |
| +16 | u16 | width |
| +18 | u16 | height |

The on-disk length of an icon is not stored. In the original file the streams are back to back in id order, so an icon ends where the next begins. The firmware does not need the end: it stops when zero-RLE has produced `streamLen` bytes.

## Stream format

Decoding has two stages. Both were confirmed on all 1239 icons: the encoder in `tools/icons.py`, which applies the rules below, reproduces every original stream byte for byte.

### Stage 1: zero-RLE (software, in `IconDecode` 0x4099ce0c)

- A non-zero byte is literal.
- `00 nn` is a run of nn zero bytes, nn = 1..255. A longer run is split greedily: `00 ff 00 ff ... 00 rest`. A single zero byte is `00 01`.

### Stage 2: Huffman-coded differences (hardware RAW codec, `HuffmanDecode` 0x4099cc1c)

- Bits are read MSB first.
- Each pixel is one symbol: a prefix code for the category (the number of extra bits, as JPEG's SSSS), then that many bits of value.

  | Category | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 |
  |---|---|---|---|---|---|---|---|---|---|
  | Code | `0` | `10000` | `10001` | `1001` | `1010` | `1011` | `1100` | `1101` | `111` |

  The firmware holds this as lengths at 0x40d96a62 and 12-bit left-aligned codes at 0x40d96a50 (9 × u16 each).
- The value follows the JPEG sign rule: with c bits, a value below 2^(c-1) means `value - 2^c + 1`, otherwise the value itself. Category 0 is a difference of 0.
- `pixel = previous + difference`. The predictor starts at 0 and runs through the whole icon with no reset at row ends.
- The encoder uses the plain difference −255..255 and never wraps it to 8 bits, so a jump from 0 to 255 costs 11 bits.
- After the last pixel the final byte is filled with 1 bits. There is no byte stuffing and no end marker.
- If width × height is not a multiple of 32 (11 icons), the last pixel is repeated up to `decodedSize`. Readers take the first width × height pixels.

The output is one byte per pixel, row by row: an index into the UI palette.

The Huffman stage runs in hardware, so the emulator cannot execute it. The model above is checked by the results instead: every stream is consumed to its exact end and every icon decodes to a sensible picture (see `contact.png`).

## IconDecoder and its limits

`IconDecode(this, id)` expands zero-RLE into a temp buffer, calls `HuffmanDecode`, copies `decodedSize` bytes to `cache + cacheOffset` and remembers the address, so each icon is decoded once. Object layout: `docs/emu-plan.md` section 3.

The buffers are allocated in the constructor around 0x4099c7f8:

| Buffer | Size | Consequence |
|---|---|---|
| Whole Icon.bin | 0x11f813 = 1177619, a literal at 0x4099c9a4 | A new Icon.bin must not be larger than the original. The whole file is read into this buffer with the file's own size. |
| Zero-RLE output | 0x54600 = 345600 | `streamLen` of any icon must stay below this. |
| Huffman output | 0x54600 | Holds for any icon up to 720×480. |
| Cache | 0x8b2b60 = 9120608, a constant at 0x40d96a74 | Sum of all `decodedSize`. Icon sizes cannot change without rebuilding `cacheOffset` and this constant. |

## Palette

The OSD layer the icons are drawn into is 8-bit indexed: the blitters store palette indices, one byte per pixel. Colours come from 256-entry tables that `ScreenControl` copies into its object at start-up (0x4072b0c8) and partly overwrites when the user picks a display colour (`ChangeColorPallet`, 0x4072baf0).

| Table | Address | Layout |
|---|---|---|
| Base RGBA | 0x40d97954 | 256 × `{u32 index, u8 r, g, b, a}` |
| Base YCbCr | 0x40d98ab4 | 256 × `{u8 index, y, cb, cr}` |
| Theme RGBA | 0x40d98154 | 12 themes × 25 × `{u8 index, 3 pad, u8 r, g, b, a}` |
| Theme YCbCr | 0x40d98eb4 | 12 themes × 25 × `{u8 index, y, cb, cr}` |

- The YCbCr values are the RGB values converted with full-range BT.601, within rounding, for every entry except index 0. To recolour an entry, change both tables. Which output path reads which table was not traced.
- A theme replaces the same 25 indices: 0x8c..0xa1, 0xc7, 0xcb, 0xcc. 0x8c..0x9c is the accent ramp from light to dark; the rest are greys and repeats of ramp colours. Theme 0 is "Display Color 1": the menu reset calls `ChangeColorPallet(0)`. All 12 themes differ. The base table has its own values in those slots, close to theme 11.
- Alpha is 0xff except index 6 (black) and 0x7d..0x8b (a grey ramp), which are 0x80, half transparent.
- Index 0 is transparent. Its table entry says alpha 1, but the icon blitters skip index 0 pixels altogether.
- Indices 0x0a..0x0f and 0xce..0xfe hold a placeholder red (fa 05 05). No icon uses them.
- The icons use 140 of the 256 indices. The others may still be used by text and by shapes the firmware draws itself.
- Several colours differ from a neighbour by one step (ff ff fe / ff ff ff / ff fe ff, 00 00 00 / 00 01 00), which keeps a colour-to-index mapping unique. The exceptions are the placeholders and, in theme 0, these groups of equal colours: 04 = a0, 92 = 9d = c7, 9a = cb, 9b = cc.

`icons.palette(main, theme)` reads these tables. `icon --check` compares it with the table the firmware itself builds when the two `ScreenControl` functions run in the emulator: equal for all 12 themes.

### How icons are drawn

`ResourceIcon::DrawIcon` (0x4096e344) picks one of five blitters by the component's orientation fields at +0x12 and +0x13 (0x4096ddf0, 0x4096dc54, 0x4096dab8, 0x4096d920, 0x4096d7fc; which is which rotation or mirror was not worked out), or 0x4096e000 when the angle at +0x14 is not 0. The plain blitter 0x4096ddf0 has three modes, chosen by fields of the `GuiPicture` component:

| Component field | Effect |
|---|---|
| +0x16 set (greyed out) | every non-zero pixel becomes 0x2b (grey 66 66 66), except index 4 (black), which stays |
| +0x17 set (recolour) | pixels equal to the "keep" colour (+0x1a) stay, every other non-zero pixel becomes the colour at +0x18 |
| neither | non-zero pixels are copied as they are |

So in a re-skinned icon, index 0 stays transparent, and index 4 is the one colour that survives greying out.

The drawing path itself was not run in the emulator: it needs live `GuiPicture`, `ResourceService` and `ScreenControl` objects. The blitters only copy indices, so the colours are fully given by the tables above.

## PNG files

`icon` writes indexed PNGs: the pixel values are the palette indices and the file carries the palette of the chosen theme, with its alpha. An editor that keeps the image indexed therefore round-trips exactly.

`build` reads a PNG in one of two ways:
- An indexed PNG whose palette is still a camera palette (any theme) is taken index for index.
- Anything else (RGB, RGBA, grey, a reordered palette) is matched by colour against `--theme`: the exact colour if the palette has it, otherwise the nearest, with a message that counts those pixels. Fully transparent pixels become index 0. For a colour that occurs twice in the palette, a pixel that still has the original icon's colour keeps the original index; a newly painted one gets the lowest index. Those indices differ in other themes, so keep the PNG indexed when that matters.

## Replacing an icon, end to end

1. Export: `kpemu.py icon all --out unpacked/icons --check`. Find the id in `contact.png`.
2. Copy `unpacked/icons/NNNN.png` to a new directory and edit it. Keep the size. Use palette colours; keep index 0 for transparent pixels.
3. Build: `icons.py build MY_PNGS --out OUT_DIR`. Only the PNGs present are replaced. The tool reports how many icons differ and refuses a wrong size or a file over the limits.
4. Results:
   - `OUT_DIR/Icon.bin` replaces `A:\Icon\Icon.bin` in the resources.
   - `OUT_DIR/main.bin` is written when any stream length changed. It is `main.bin` with the index table replaced, and nothing else.
5. Repack the firmware file from the new `main.bin` and resources and fix the checksums. `tools/kpmod.py build` does steps 3 to 5 for a mod that calls `fw.icon(id, png)` (`docs/mods.md`, example `mods/icon_example.py`). Nothing is flashed without the owner's approval.

### What changes in main.bin

When an icon's encoded length changes, the table at file offset 0xd90970 (24800 bytes) changes in two fields:
- `streamLen` of the replaced icon;
- `offset` of every icon stored after it.

`decodedSize`, `cacheOffset`, width and height stay, because sizes stay. If every replaced icon happens to encode to the same on-disk length and `streamLen`, the table is unchanged and no `main.bin` is written.

### Limits

- Icon.bin has no spare room: the firmware's buffer is exactly the original size. If the new layout is larger, `build` stores identical streams once and points their entries at the same offset. The original has 6 such pairs, worth 3609 bytes. The firmware's `IconDecode` decodes such a file correctly in the emulator.
- Beyond that, make room by simplifying icons: a pixel equal to the one before it costs 1 bit, and the zero bytes such runs produce shrink further in zero-RLE.
- Raising the buffer literal at 0x4099c9a4 (file offset 0x99c9a4) would lift the limit, but the memory pool's headroom is unknown. Untested.

## What is verified, and how

| Claim | Evidence |
|---|---|
| Zero-RLE, cache placement | firmware `IconDecode` in the emulator equals the Python decoder for all 1239 icons (`icon all --check`) |
| Huffman model | all streams end exactly; pictures are right; the hardware stage itself cannot be emulated |
| Encoder | `encode(decode(x))` is byte-identical to the original for all 1239 icons |
| Rebuild | Icon.bin and the index table rebuilt from the exported PNGs are identical to the originals |
| Rebuild with changes | firmware `IconDecode` on a rebuilt file with two edited icons and shared streams returns the edited pixels (one-off test) |
| Palette | equals the table the firmware builds in the emulator |
| PNG reader | files re-saved by PIL and ImageMagick (RGB, RGBA, grey, grey+alpha, 4-bit indexed, adaptive filters) read back to the same pixels (one-off test) |
| On the camera | nothing: no modified file has been flashed |
