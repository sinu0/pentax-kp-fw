# RAW shots in QEMU

With the format set to DNG, PEF or either plus JPEG, a shot on the QEMU machine gives files that LibRaw and exiftool read, and the camera goes on working (`tests/test_qemu_raw.py`). [F] = read in the firmware, [R] = seen in real KP files, [G] = guessed.

## What happens in a shot

1. The bayer frame. No sensor or image macro is modelled, so nothing puts a frame into memory. `raw_frame` (`kp-stub-capture.c`) writes one where the codec is about to read it, at the entry of `FUN_403b49b8` (config r1: +6 kind, +7 DNG, +8 width, +0xa height, +0xc source, +0x10 destination, +0x14 limit, +0x18 length out, +0x1e status out, +0x20 first prediction, +0x68 table index) [F]. The config sits at +0x3210 of its `BackEndProcessRecipe`; the black level is the halfword at +0x3a8 [F].
2. The encode: `RawCodecService::Codec` (0x40507b0c) programs the codec at 0x200e0000 and waits for GIC 84 (`kp-stub-rawcodec.c`, `kp-rawenc.h`).
3. Development and the JPEGs (the DNG's preview is one) as in a JPEG shot, from the same picture.
4. DNG only: the 160x120 thumbnail as uncompressed RGB, `ColorSpaceConvertService::ConvertYCbCrToRgb` (0x403c1a80), a second wait that nobody ended.
5. The firmware writes the headers: for DNG the 0x48 bytes of JPEG header before the coded data and FF D9 after them (`CreateCompressedRawHeader`, 0x404bc270) [F].

**The frame:** 6112 x 4060, 16 bits little-endian per sample, value in the low 14 bits, RGGB, pitch 12224 bytes. Size and limit (49629440 = 6112 x 4060 x 2) come from the registers [F]. The low 14 bits: when the codec gives up, the firmware stores the same frame uncompressed as 16-bit samples with BlackLevel 64 [F, seen in QEMU]. Active area 28 54 4060 6082, picture from (60, 44), black borders around it [R, tags].

## The codec's registers (0x200e0000)

Names from the driver's own dump (0x4039acb4) [F].

| Offset | Name | Contents |
|---|---|---|
| 0x00 | RCTL0 | bit 0: reset, pulsed before a job |
| 0x04 | RCTL1 | bit 0 start; bits 6 and 7 both set for DNG, clear for PEF; bits 8-9: 0 = 14 bits, 1 = 12 bits, 2 = bytes; bit 10 decode; bit 12 set for another 14-bit layout (a shot does not use it) |
| 0x08 | COND | bits 0-2: 0 done, 1 over the limit (the firmware tries a flat table if it may, else stores the frame uncompressed); 2 and 3 are errors with unknown meaning |
| 0x0c, 0x40 | RINTF, RINTE | interrupt flags (write 1 to clear [G]) and enables, 0x31; bit 0 = done, bits 4 and 5 end in an assertion of the driver |
| 0x44, 0x48, 0x4c | HSIZE, VSIZE, DSIZE | width, height; bytes in the byte-wise mode |
| 0x50, 0x54 | MSA, MDA | source and destination, 16-byte aligned |
| 0x58 | DEFINIT | first prediction: 0x2000 for DNG, 0 for PEF |
| 0x5c, 0x60 | CLMT, CCNT | limit and coded length in bytes |
| 0x80, 0xa0 | CODE, LEN | 15 halfwords each: Huffman code (from bit 15 down) and its length per difference class |

The start bit clears itself at the end [G]: the firmware leaves it set and sets up the next job with read-modify-writes, which would start the codec again and again.

**The coding.** DNG and PEF use the same coder: each sample minus the one two to the left, coded as a class and its bits. DNG predicts the first two samples of a row from the row above and puts 00 after FF; PEF predicts them from the row two above and stuffs nothing. The last byte is filled up with ones. Checked, not guessed: the pixels that LibRaw reads from a real DNG and a real PEF, coded again, give the same 29 MB byte for byte (`tests/test_raw_codec.py`).

## A QEMU DNG next to real ones

Compared tag by tag with five real DNGs (ISO 400 and 3200): the same tags with the same types and counts in all directories (main, RAW, preview, Exif, GPS; only the Artist text has another length), and the same MakerNote tags as the two files looked at. The same values for sizes, 14 bits, one strip, CFA pattern, crop and active area, DNG version, the JPEG header with its Huffman table, the FF filling before the preview, the 6016x4000 preview. Different:

- BlackLevel and WhiteLevel: 64 / 16318 at ISO 100, 1024 / 15358 at ISO 3200, 2048 / 12285 at ISO 25600; the real files have 128 / 16254 at ISO 400 and 512 / 15871 at ISO 3200. BaselineExposure -0.51 against +0.49. Both are one EV apart, and MakerNote DynamicRangeExpansion is On in the real files and Off in QEMU: probably the highlight correction setting, not a gap [G] (not tried with it on).
- ColorMatrix1/2 rows 1 and 3 and AsShotNeutral (0.463 1 0.612): no factory calibration in QEMU (`--adjust`), and white balance is not measured.
- The picture has 256 levels, no noise, no lens shading, and the same brightness whatever Tv, Av and ISO are. Its colours are the inverse of the DNG's own ColorMatrix2; very pure blues and reds lie outside what the sensor can give and come out less pure. At ISO 25600 the lightest parts are over WhiteLevel.
- Date, exposure, lens, flash and battery are the emulator's (Exif says that the flash fired).

## Not modelled

- Decoding, so the camera's own RAW development; and the byte-wise mode of `EncodeData` (0x403b46cc), which a shot does not use. Both log `rawcodec: mode ... is not modelled` and end with status 3 [G].
- Pixel Shift and multi-exposure RAWs were not tried.
