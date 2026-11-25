# Decisions log

Unattended run 2026-11-24/25. Every decision here was made without the owner and is open for review.

| # | Decision | Why | Alternatives rejected |
|---|---|---|---|
| 1 | Function-level emulator on Unicorn (Python) first; level 2 also on Unicorn (revised, see #14) | Unicorn runs single functions in 0.13 s with no hardware model; QEMU needs a model of the board's peripherals | Starting with QEMU: weeks before the first useful result |
| 2 | No MMU and no reset code in Unicorn; flat VA = PA with the C runtime init only | The L1 table is flat for the regions we use; this saves the boot path | Emulating the reset path: needs the PL310/SCU and boot pins first |
| 3 | One `Emu` class, stubs as a dict, targets as plug-in modules `emu/targets/<name>.py` | Extending means adding a file; the core never changes per feature | A class hierarchy or plugin registry: more code, no gain yet |
| 4 | Firmware binaries and unpacked data stay out of git | Ricoh copyright; they can be regenerated from the public download | — |
| 5 | Nothing is flashed to the camera during the unattended run | There is no known unbrick path; flashing needs the owner present | — |
| 6 | Symbol recovery runs on the default model, not Fable | Fable's safeguards stopped the first attempt; the task is not hard enough to need Fable | — |
| 7 | The packer keeps header field 0x38 as in the original | Reversing the camera's updater showed it never reads 0x38, and the header is not written to NAND. The updater's own validation routine, run in the emulator, accepts a rebuild with changed main code (`docs/fw-format.md`). 0x38 may matter only for SoC-ROM SD-boot recovery, which is not in this file | Computing a guessed value: no algorithm matched |
| 8 | Resources may change size, since the table holds explicit offsets | Lets icons and screens be replaced freely | Same-size only: too limiting for a re-skin |
| 9 | The compressor reproduces Pentax's matching rules (DSP byte-identical, main 772/811 blocks) rather than being merely valid | Smaller diffs against the original; the updater sees a familiar stream | — |
| 10 | Icon.bin rebuilds must fit the original buffer (1177619 B, literal at 0x4099c9a4); duplicate streams are shared to make room. Raising the literal is postponed | The heap pool's headroom is unknown; growing the buffer could break unrelated allocations | Raising the buffer literal now: untested risk |
| 11 | Icon PNGs are exported indexed (pixel = palette index) | Exact round-trip; editors keep the palette | RGBA-only export: lossy re-quantisation |
| 12 | Region 0x7e0200 is renamed from "dsp" to "subcpu" (`subcpu.bin`) | It is the Renesas RX113 sub-MCU image, flashed over serial | — |
| 13 | `pfw.check()` decodes every packed region before a file is accepted | The camera's updater never checks the main LZ stream; a broken stream would brick at boot | — |
| 14 | Level 2 (full system) also uses Unicorn + Python, not a custom QEMU machine | Four chips (CC, RX113, SRIC, PPU) and the NAND/FAT stack must be faked at service level, which is one line in Python and C plus a hypercall in QEMU. The prototype already boots reset → MMU → RTOS tick → idle, deterministically. Switch criteria are in `docs/soc-plan.md` §4 | QEMU machine: slower iteration, no stub mechanism; hybrid: the cost of both |
| 15 | Mods are Python files `mods/<name>.py` with `apply(fw)` and an optional `verify(emu)`; `fw.patch` requires the original bytes | A new mod is one file; a mod written for another firmware version fails loudly instead of corrupting it | YAML/JSON patch lists: cannot express verification |
| 16 | `kpmod build` writes the output only after `pfw.check`, the camera's own validation routine, a diff against the original, the core selftest and each mod's `verify` all pass | Catch every error we can before the owner flashes | — |
| 17 | Resource size limits: JPEGs ≤ 142955 B (fixed buffer in `JpegDecoder::Create`), Icon.bin ≤ 1177619 B, other A:\ files ≤ their original size | The loaders read into fixed buffers with no size check | Raising the buffers: unverified heap headroom |
| 18 | The packer reuses Pentax's original compressed blocks wherever the decoded data and its 8 KB back-reference window are unchanged | The camera decodes with hardware we cannot test; Pentax-encoded blocks are known to work on it, so only the patched blocks rely on our encoder | Recompressing everything: 39/811 blocks would differ from Pentax output for no reason |
| 19 | Run the CC core for real (`--cores 2`) instead of faking `CoreCommunicationService` | The IPCU mailbox model was enough for the real CC to answer every DC command; AF, keys and power live on the CC, so a fake would block those later | 1-core fake: cheaper per run, a dead end for AF/keys |
| 20 | No more than 2 agents at once, and only one of them on Fable | The usage limit ran out twice with 5 Fable agents in parallel (owner's request) | — |
| 21 | The CC's key matrix is modelled at its serial port-chip boundary (two CC taps), with a key-script API (`--keys`) | The real CC scan code runs and publishes the switch block, so every key travels the camera's own path | Writing the switch block directly: skips the CC logic we need for AF/keys later |
| 22 | JPEG decode is done on the host with ImageMagick, raising the codec IRQ so the firmware's completion path runs | The menu backgrounds need it; the hardware codec is not worth modelling | Black fill: the menu would assert without completion anyway |
| 23 | Priority is emulation and understanding the firmware; new mods and improvements wait (AF-C and zebra findings stay proposals) | The owner's request | — |
