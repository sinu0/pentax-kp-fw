# RX113 boot supervision and the "SD BOOT mode" (fw 1.31)

> Files under `emu/soc/`, `tests/test_soc_*.py` and `soc run` belong to the Python emulator retired on 2026-11-30 (decision #38); read them with `git show 43767fb:<path>`. On QEMU: `qemu/hw/misc/kp-stub-rx113.c`, `tests/test_qemu_rx113_boot.py`.

Source: `unpacked/subcpu.bin` (Renesas RX113, RXv1, little endian) in headless Ghidra, 2026-11-25. Stage 3 of `docs/recovery-plan.md`.

## Result in short

- **The hypothesis "the RX113 restarts the M-7M with the ROM's SD start selected" is rejected.** On a failed power-up handshake the RX113 prints "HS error, SD BOOT mode." and then does nothing to the M-7M. It drives no strap, gives no reset pulse, and does not retry. It keeps the DSP powered and waits.
- "SD BOOT mode" is the RX113's name for "the DSP runs something that does not do the handshake". The factory SD Writer (started by `main` from the button check) is such a program. The RX113 lets it run with power on, with no time limit.
- So the RX113 does not choose the boot source. Whatever selects an SD start (the SoC's mode pins, or the ROM's own fallback) is outside the RX113. If the ROM ever starts from the card by itself, the RX113 will keep it powered. That part is useful for recovery.
- `[0xd0000000] & 7` looks like latched mode pins of the SoC. The main firmware's NAND driver reads the same field to pick NAND settings. See "DC side" below.

## Import

```sh
tools/ghidra/rx.sh          # install the RX module if missing, import, analyze, export, ~20 s
tools/ghidra/rx.sh update   # re-apply tools/ghidra/rx113-names.txt and re-export
```

- Ghidra 12.2 has no RX processor. `rx.sh` copies the SLEIGH-only module from `redballoonsecurity/rx-proc-ghidra` (pinned commit) into `ext/ghidra_12.2_PUBLIC/Ghidra/Processors/RX` and compiles it. Language `RX:LE:32:RXv2`, which decodes RXv1.
- Load address 0xfffe0000 (128 KiB flash ending at 0xffffffff). The fixed vector table at 0xffffffd0 has the reset vector 0xfffe0000 at 0xfffffffc. The relocatable table (INTB) is at 0xfffe07c0.
- The task's string offsets are file offsets; address = 0xfffe0000 + offset. All seven were verified.
- Program `subcpu.bin` in `ext/ghidra-proj/kp.gpr`. Pseudo-C in `unpacked/decomp-rx/` (419 functions, same layout as `unpacked/decomp/`). Names in `tools/ghidra/rx113-names.txt`.
- Clock: CMT0 runs at PCLK 32 MHz / 8, compare 3999, so 1 ms ticks at RAM 0x854 (`cmt0_init` 0xfffe1a2a). `delay_us` counts CMT0 steps of 0.25 µs.
- Port registers use the standard RX layout: PDR 0x8c000+n, PODR 0x8c020+n, PIDR 0x8c040+n, PMR 0x8c060+n, PCR 0x8c0c0+n. Pin names below follow that layout (n = 9 is P9, n = 0xe is PE). The RX113 pin list was not checked against the hardware manual.

## Pins

| RX113 pin | Dir | Other end (DC pin) | Role | Evidence |
|---|---|---|---|---|
| PE.6 | in | DC PB6 (`m_pcPortMtos`) | DSP_TO_CPU_1, boot handshake request | strings, protocol match |
| PE.7 | in, IRQ7 | DC PB7 (`m_pcPortMtos2`) | DSP_TO_CPU_2: low = DC firmware started; later a request line | strings, `isr_71` |
| P9.1 | out | DC P6.3, ext int 14 (`m_pcExtIntPortStom`) | CPU_TO_DSP answer in the boot handshake | protocol match |
| P9.2 | out | DC PE.7, ext int 22 (`StoM2`)? | used in the FW loader ("DTOC2 High.") | hypothesis |
| P9.0 | out | DC ext int 17 (SSHS) | message handshake out (`msg_hs_high`) | role match with `rx113.py` |
| PD.3 | in | DC PB5 (MSHS) | message handshake in | role match |
| PD.1 | in, IRQ1 | main switch | 1 = on (inferred) | `isr_65`, "turn off after update" wait |
| P1.0 | in | unknown wake input | ends the SD BOOT hold (low, then high) | `hs_error_hold` |
| P1.7 | in | card door | 1 = closed (switch byte 0 bit 7) | `switch_scan` |
| P0.7, P0.2 | in | board straps | board mode 0..3, 3 = "PP Final" | `main` |
| P5.4, P5.5, PA.4, PE.5, PB.0, PB.6, PB.7, PE.3 | out | DSP power and reset | power-on order below | `dsp_power_on` |
| P2.7 | out | | low while powered, 16 ms high in power off (discharge?) | `dsp_power_off` |
| PE.2 | out | | 210 pulses, then high, before the rails | `pe2_pulse_train` |
| PE.0, PE.1 | out after power on | | PE.0 = 1, PE.1 = 0, set 6 ms after PB.6/PB.7 | `dsp_power_on` |

The DC side pins come from the emulator: the GPIO objects of `CpuHandShakeService` at the time HandShake runs (data register, bit mask).

## State machine

Addresses are in `subcpu.bin`. RAM 0x63f bit 7 = "DSP active".

```
reset (0xfffe0000) -> crt_init_sections: clears all flags (RAM 0x4..0x854 except .data)
main 0xfffe0cb0 -> init_hw -> init_power_check 0xfffe0e4d:
    after 100 ms: main switch on -> active
                  or cold start (RSTSR2.SWRF = 0) with P1.0 low -> active
    else standby
loop: active_run 0xfffe0f57 while active, standby_run 0xfffe1151 otherwise

standby_run: dsp_power_off, wait for a wake factor (IRQ0/1/4/5), boot_factor_eval ("Boot : ")
    wake factor 0..3 -> active; 0xfc..0xff -> "Boot trigger Error." in active_run, back to standby

active_run:
    dsp_power_on 0xfffe49a3 ("DSP Power ON.")
    dsp_boot_handshake 0xfffe4687:
        P9.1 = 0
        wait DTOC2 (PE.7) low ........ 2000 ms   else "HS Timeout, waiting for DSP_TO_CPU_2 Low."
        (P9.0 = 1 if 0x63f bit 1)
        wait DTOC1 (PE.6) high ....... 10000 ms  else "HS Timeout, waiting for DSP_TO_CPU_1 High."
        P9.0 = 0, P9.1 = 1
        wait DTOC1 low ................ 200 ms   else "HS Timeout, waiting for DSP_TO_CPU_1 Low."
        P9.1 = 0
        main switch off at any step -> -2
     0 -> "System Activate.", sends 0x58, 0x4e, 0x41, 0x40, 0x53 to the DC, active loop
    -2 -> "System activation omitted." (only when 0x63d bit 2)
    -1 -> "HS error, SD BOOT mode." -> hs_error_hold 0xfffe12f7:
          if main switch on: wait P1.0 low, then wait P1.0 high (no timeout)
          sw_reset 0xfffe4e56 (PRCR = 0xa502, SWRR = 0xa501)
```

Details:
- The handshake first waits 100 ms (while the main switch is on). The 2 s window counts from the handshake start, the 10 s window from the end of the DTOC2 wait. A DTOC2 timeout sets the error flag, but the code still waits for DTOC1. A DC that never answers gives the three timeout lines at 2 s, 12 s and 12 s, then "HS error".
- A DC that is late (DTOC2 low after 2 s) still gets its answer on P9.1, so the DC thinks the handshake worked. The RX113 counts it as failed anyway.
- After `sw_reset`, `ports_init` drives every output low, so the DSP loses power at once. Then `init_power_check` runs. With the main switch still on, it powers the DSP again and repeats the handshake. With the switch off it stays in standby (SWRF is set, so the P1.0 rule does not apply).
- So the only "retry" is: one P1.0 low-high cycle gives one RX113 reset, one power cycle of the DSP and one new handshake. There is no counter and no button combination in this path.
- Nothing in this path is stored over the reset. All RAM flags are cleared by `crt_init_sections`; data flash is not written.

DSP power-on order (`dsp_power_on`): MTU0 PWM on (PMR0 bit 4), PA.7 = 0, PE.2 pulse train, 2 ms, [board 3: PE.3 = 1, 0.5 ms], P5.4 = 1, P2.7 = 0, PA.4 = 1, 2 ms, P5.5 = 1, 1 ms, PE.5 = 1, 1 ms, PB.0 = 1, 2 ms, [board 3: `0xfffe3801`], PB.6 = 1, PB.7 = 1, 6 ms, PE.0/PE.1 to outputs. Power-off undoes it in reverse and drops PB.6/PB.7 first, so one of them is very likely the M-7M reset.

## DC side (`CpuHandShakeService`)

HandShake is `0x4041b48c`. Pins from `CpuHandShakeService::Create` (`0x4041afd0`) and the emulator:
1. `0x4041b1b8`: MTOS (PB6) and MTOS2 (PB7) low and output; the two StoM external interrupts off and cleared.
2. MTOS high (`0x4041b468`).
3. Wait for StoM (P6.3) high, polling every 1 ms, 200 ms limit (`0x4041b410`); timeout = result 1.
4. MTOS low (`0x4041b3ec`).
5. Wait for StoM low, 200 ms (`0x4041b394`); timeout = result 2.
6. Log "cpu handshake result : %d"; the result byte is at this+0x2c.

MTOS2 going low in step 1 is the RX113's "DSP_TO_CPU_2 Low". MSHS (PB5) and SSHS (ext int 17) are not part of this handshake; they belong to `CpuCommunication` messages.

In the emulator the DC calls HandShake at about 250 ms of guest time, well inside the 2 s window.

## `[0xd0000000] & 7`

- The SD Writer (`FUN_40006adc`) stores it and goes on to read `SDRAM.PAR` whatever its value. Only the NAND part (`NAND.PAR`, `DATA.BIN`, the write) needs 0 or 4; else error 9.
- The main firmware reads the same field in the NAND controller set-up `FUN_406d76b4`, called from `FUN_4062aacc` (controller 0x32800000): 0 → 0x10, 1 → 0x18, 2 → 0x12, 3 → 0x1a, 4..7 → 0x10. Bit 0 adds 0x08, bit 1 adds 0x02 and clears byte 0x41012113. Bit 2 changes nothing there.
- Bits 28..31 of the same word are the chip version (`0x408f6814`).
- Reading: bits 0..2 are latched mode pins. Bits 0..1 describe the NAND (the KP's board gives 0). Bit 2 is something the NAND driver ignores, and the SD Writer accepts both values. That fits "bit 2 = boot source" (for example NAND vs. card), but nothing proves it. No code writes this word.

### Boot ROM (reported, GitHub issue #1, 2026-12-09)

Read by the issue's author from a boot ROM dump of a KP body (64 KiB at 0xFFE00000, linked at 0x12000000; the later full image is 128 KiB). Static reading of a dump we do not have, so nothing here was checked by us:

- `[0xd0000000] & 7` = 0..3 (bit 2 clear): NAND start. The ROM reads block 0, checks `FUJITSU!`, takes the ECC and timing words from the header (as in `recovery-plan.md`, "the real block 0"), reads 128 blocks to 0x40000000 and jumps to header +0x18 = 0x40300000.
- `& 7` = 4 (bit 2 set): a FAT12/16/32 loader opens `DATAXXXX.BIN`, else `SDRAM.PAR` / `SD.DAT` on the other medium. So bit 2 is the boot source. No signature check on either path.
- Bit 12 (0x1000), or a failed `FUJITSU!` check, ends in a service loop at 0x12002A18 that looks like a UART command loop.
- The ROM has no software decompressor although NAND holds the compressed stream; the author infers that the NAND controller unpacks it during the "mode 3" read. If so, a changed image must keep Ricoh's block boundaries and sizes.

Which strap or pad drives these bits on the KP board stays unknown.

## What the ROM's SD start might read

All of this is unverified; the ROM is not available.
- The SD Writer's three files in the card's root, FAT 8.3 names: `SDRAM.PAR`, `NAND.PAR`, `DATA.BIN` (sdram code + sram code). Correction from `docs/sdwriter.md`: `SDRAM.PAR` is not applied by the SD Writer; its 36 values are stored in NAND block 0 page 0 (the `FUJITSU!` boot header) for whatever reads that page at boot. Its code and data fit in 0x40000000..0x40017000 (92 KiB), under the 0x80000 "sram code" limit. Both point to a program that a ROM could load into SRAM.
- Factory update names in the DC: `C:\KB581.BIN` (type 0), `C:\KB581FLD.BIN` (1), `C:\KB581B.BIN` (3), `C:\KB581FLL.BIN` (4), `C:\KB581CPU.BIN` (6), next to the user file `C:\FWDC232B.BIN`. These are read by the running firmware, not by a ROM.
- Header 0x38 (0x74e56466) sits where 0x44 holds the sub-CPU byte sum, so it is probably a check value of the main image. No code in `main.bin` or `subcpu.bin` reads it. The RX113 never sees the update header.
- Public notes: no Milbeaut M-7M, MB86S7x or SC2000 boot-ROM documentation was found (searches on 2026-11-25). The Linux tree has only M10V (SC2000A) device trees, without boot details.

## Emulator model

`emu/soc/stubs/rx113.py` models only what can be seen from outside: the windows of 2 s and 10 s, the four log lines, and the hold with the DSP powered. HandShake called within 2 s means success. Later or never means "HS error, SD BOOT mode." and `machine.rx113.state == "sd_boot_hold"`. There is no SD-start line to assert, because the RX113 has none. No RX interpreter is needed for this; the logic is small and fully traced. `tests/test_soc_rx113_boot.py` checks a dead DC (core 0 halted) and a normal boot.

## Open hypotheses

- What P1.0 is: a wake input that ends the hold (maybe a button or the battery/grip contact). It decides how a user would leave the SD BOOT hold.
- Which of PB.6 / PB.7 is the M-7M reset, and what the other one is.
- Which pins or test pads set the mode bits `[0xd0000000]` on the KP board (what bit 2 selects: "Boot ROM" below).
- Whether the M-7M ROM falls back to the card when the NAND start fails, or only starts from it when the mode pins say so.
- Whether the ROM reads the same three files as the SD Writer, and what header 0x38 checks.
- PE.0 = 1 / PE.1 = 0 after power on: their purpose (not straps, since they come after the reset release).
- Switch byte 0 from `switch_scan` is P1 & 0x83 | 0x78, so bit 2 always reads 0. That does not fit the "disp = bit 2" reading in `rx113.py`; to check.
- The FW loader path (`fw_loader` 0xfffe6927, entered from the DC message handler at 0xfffe4238) has its own handshake with 15 s limits and was only read briefly.
