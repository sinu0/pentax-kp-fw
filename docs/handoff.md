# Pentax KP firmware — handoff

Goal: better video, better AF, features inspired by Sony bodies. Nothing is flashed to the camera without explicit owner approval.

## Findings (fw 1.31, `fwdc232b.bin`, sha256 6c3cb030…734bb3)

- No encryption. Same container as K-S1/K-S2 (pfwtool): header `PENTAX KP`, SYSV sum of all LE u32 = 0.
- Main code at 0x200: LZ blocks; stored block marker 0xE000 = 0x6000 raw bytes. Unpacks to 0x12fffe8 bytes (header @0x34), packed 0x639a3e (header @0xa0). `tools/pfw.py` asserts both.
- ARM little-endian, load base 0x40000000 (313/337 debug symbols land on `push`).
- Resources at 0x800200 (90 files): `A:\cmd_dc.txt` / `cmd_cc.txt` = debug command → address maps (417 named functions: `camctl_startmovierec`, `CAF_SetSearchParam`, `SW_movie`…). E:\ = factory calibration (sensor, shading, pixels).
- Many C++ names/strings in code: `GetMaxBitRate`, `GetTargetBitRate`, `GetMovieResolution`, `C:\MOVIE%04d.raw` (debug raw dump), `DEBUG_MOVIE`.
- Unknown second partition at 0x7e0200 (also LZ-like); header fields @0x38, @0xa4, @0xb0 look like per-part checksums.

## Limits to keep in mind

- 4K: PRIME IV bodies never got it; most likely sensor readout/encoder bound, not firmware.
- Phase AF (SAFOX 12) is a separate module; firmware can tune logic (tracking, CAF params, LV contrast AF), not add points or on-sensor PDAF.
- Sony code can't be ported (different SoC, closed code); only ideas reimplemented.
- No known unbrick path for Pentax bodies: a bad flash likely means service.

## Tasks

- [x] Download fw 1.31 and identify the container format
- [x] Write unpacker `tools/pfw.py` with header self-checks
- [x] Confirm load base 0x40000000 from `cmd_dc.txt`
- [ ] Load `main.bin` in Ghidra (ARMv7 LE, base 0x40000000) and import `cmd_*.txt` as labels
- [ ] Find bitrate tables behind `GetMaxBitRate`/`GetTargetBitRate`
- [ ] Find the movie size/time limits (4 GB / 25 min) and fps tables
- [ ] Map CAF/AF tracking parameters (`CAF_SetSearchParam`, `CTrackObjectPipe`)
- [ ] Decode partition 0x7e0200 and header checksums @0x38/@0xa4/@0xb0
- [ ] Write a matching LZ compressor and prove round-trip (repack original → identical checksums)
- [ ] Check how the camera validates the file before flashing (updater code path)
- [ ] Find a safe way to run code without flashing (debug commands, card autoexec) before any flash
- [ ] List Sony-style features worth reimplementing (zebras, false color, longer rec, AF tracking UX) and rate feasibility
