# Our USIO / SDHCI / timer models against mainline Linux (Milbeaut M10V)

Read in `torvalds/linux` (master, 2026-11): `drivers/tty/serial/milbeaut_usio.c`, `drivers/clocksource/timer-milbeaut.c`, `drivers/mmc/host/sdhci-milbeaut.c`, `sdhci_f_sdh30.c/.h`, `arch/arm/boot/dts/socionext/milbeaut-m10v.dtsi`. Compared with `emu/soc/devices/{usio,timer32,sdhci}.py`, `qemu/hw/misc/kp-usio.c`, `kp-timer32.c` (the QEMU board uses the stock QEMU `sdhci` at 0x36000000) and `docs/mmio.md`. M10V is a later chip (Cortex-A7); the block layouts match, the bases and IRQ numbers do not (M10V: USIO ch1 0x1e700010 SPI 141 rx / 149 tx, reload timer 0x1e000050; no SDHCI node in the dts). Linux cannot confirm anything about the KP's addresses or IRQ ids. Python and QEMU models agree with each other on every row below unless noted.

Verdicts: matches = same meaning; consistent = fits Linux but Linux does not pin it down; differs / missing = something a Linux-style driver would see wrong.

## USIO (byte registers, channel stride 0x10)

| Reg / bit | Linux meaning | Our model | Verdict |
|---|---|---|---|
| layout +0 SMR, +1 SCR, +2 ESCR, +3 SSR, +4 DR (16 bit), +6 BGR, +0xc FCR, +0xe FBYTE | same offsets | same | matches |
| SCR bit 0 TXE, 1 RXE, 3 TIE, 4 RIE | enables | RIE gates RX irq, TIE gates TX irq | matches |
| SCR bit 2 TBIE | TX-bus-idle interrupt enable; Linux `start_tx` sets it, `tx_irq` runs only if SSR.TBI | ignored: TX irq = (TIE or FCR1.FTIE) and ready | missing: a driver that uses TBIE alone gets no TX interrupt |
| SCR bit 7 UPCL | programmable clear: resets the channel (Linux pulses it in startup/termios) | stored only, state not cleared | missing |
| SSR bit 0 TBI, 1 TDRE, 2 RDRF | idle, TDR empty, RX data | TBI and TDRE set together (one char time), RDRF while RDR full | matches (TBI never differs from TDRE) |
| SSR bit 3 ORE, 4 FRE, 5 PE, 7 REC (write clears errors), BRK | error flags | never set; writes ignored | missing (harmless: no line errors modelled) |
| ESCR (L_* length, P, PEN, FLWEN bit 7) | 8N1 etc. and auto flow control | plain storage | consistent (not used by the model) |
| SMR bit 0 SOE, bit 3 SBL | output enable, 2 stop bits; Linux leaves bits 7..5 = 0 (async) | bits 7..5 = 2 mean CSIO (docs/mmio.md) | consistent: Linux only ever writes mode 0 for UART; CSIO is not in the Linux driver |
| BGR | 16 bit divisor = uartclk / baud - 1 | fixed 115200 character time; firmware writes 0x6cf | consistent: 0x6cf + 1 = 1744 gives a 200.9 MHz clock at 115200 (200 MHz assumed in `usio.py`; 0.45 % off, so the real clock is probably 201 MHz or the divisor is rounded) |
| FCR bits 0 FE1, 1 FE2, 2 FCL1, 3 FCL2, 4 FSET, 9 FTIE, 10 FDRQ, 11 FRIIE | FIFO enables, clears, TX-FIFO irq enable, data request, RX-idle irq enable | FCR1 bit 1 = FTIE (FCR bit 9), bit 2 = FDRQ (FCR bit 10): same | matches |
| FCR bits 2/3 FCL1/FCL2 | clear TX / RX FIFO | ignored: CSIO `fifo_rx` count is not cleared | missing: a CC AF-link reset of the RX FIFO leaves stale FBYTE2 |
| FCR bit 11 FRIIE | RX interrupt when the RX FIFO goes idle | not considered: RX irq only on RIE with a byte in RDR | missing |
| FBYTE low byte (+0xe) | TX FIFO fill (Linux: free space = fifosize - low byte) | always 0 (TX instant) | matches in effect |
| FBYTE high byte (+0xf) | RX FIFO count (Linux reloads its rx loop count from it) | `fifo_rx` for CSIO bytes; AF sensor link reads it | matches; confirms the CC's "wait for FBYTE2 = reply length" use |
| IRQs | two lines per channel, RX and TX, level | two lines, level, only ch 5 mapped (206/207) | matches; channels 0..4 have no GIC id mapped (`IRQ` dict) |

## Reload timer

| Reg / bit | Linux meaning | Our model | Verdict |
|---|---|---|---|
| stride 0x10: TMCSR +0, TMR +4, TMRLR1 +8, TMRLR2 +0xc | same | TMCSR, TMR, TMRLR (+8) | matches; TMRLR2 +0xc has no row (reads 0, write dropped) |
| TMCSR bit 0 TRG, 1 CNTE, 2 UF, 3 INTE, 4 RELD | start/load, enable, underflow, irq enable, reload | same; TRG reads 0 | matches |
| TMCSR bit 5 OUTL | output level (PWM/pulse mode), unused by the clock drivers | stored, no effect | consistent |
| TMR | down counter (Linux clocksource returns `~TMR`) | counts down from TMRLR, period = TMRLR + 1 | matches (reload `0xffffffff` gives a 2^32 period; QEMU uses uint64 there) |
| TMRLR2 | Linux writes `~0` next to TMRLR1 (second reload for the PWM/duty modes) | unmodelled | missing, harmless for timing |
| CSL clock select | Linux writes `CSL_DIV2` = 0 (divide by 2) | bits 10..12, rate = 27 MHz >> 2*CSL, CSL 3 = event input (AF motor) | consistent: a 54 MHz source with /2, /8, /32 gives 27, 6.75, 1.6875 MHz, exactly our table and the "timer 7 reloads 168750 = 100 ms at CSL 2" finding. Linux does not show the field's bit position |
| one-shot | TMCSR = CNTE\|TRG\|INTE without RELD after loading TMRLR1 with CNTE clear | fires once | matches |
| periodic | RELD set | reloads, raises every underflow | matches |
| IRQ ack | handler reads TMCSR, clears UF, writes the value back (TRG = 0, CNTE stays) | write with UF clear acks and does not restart | matches |
| stop | clear CNTE | freezes the count, keeps underflow state | matches |

## SD host (0x36000000)

| Reg / bit | Linux meaning | Our model | Verdict |
|---|---|---|---|
| standard SDHCI layout, ADMA2 32 bit at +0x58, SDMA | Linux uses the generic sdhci core | register rows as in the SDHCI spec | matches |
| CLOCK_CONTROL +0x2c: INT_EN bit 0, INT_STABLE bit 1, CARD_EN bit 2; software reset byte (bits 24..26) | `sdhci_milbeaut_reset` enables INT_EN, resets, sets CARD_EN, polls INT_STABLE (10 ms); `f_sdh30_reset` writes 0xBC01 if the register is 0 (reset needs the internal clock) | INT_STABLE follows INT_EN, reset completes at once | matches (docs/mmio.md line 227 is right) |
| quirk CLOCK_BEFORE_RESET | clock must run before the reset | no effect needed | matches |
| PRESENT_STATE bit 19 | quirk INVERTED_WRITE_PROTECT: 1 = card is write protected | model returns 0x00FA0000, bit 19 = 1 ("write-protect pin") | differs, if the KP behaves like Linux a Linux-style driver sees a read-only card; writes are not modelled anyway. Unverified for the KP firmware (task below) |
| PRESENT_STATE bit 16 card inserted | set by card detect; `F_SDH30_TEST` (+0x158) bit 6 forces it for non-removable hosts | bit 16 only with `--sdcard`; +0x158 has no row | missing, only matters for an eMMC-like host, not the KP's slot |
| F_SDH30 words AHB_CONFIG 0x100, TUNING_SETTING 0x108 (bit 16 CMD_CHK_DIS), IO_CONTROL2 0x114 (bit 19 CRES_O_DN, bit 18 MSEL_O_1_8), ESD_CONTROL 0x124 | bus setup; 1.8 V switch = CRES_O_DN, MSEL_O_1_8, release CRES_O_DN | no rows: reads 0, writes dropped | missing; Linux only read-modify-writes them and never polls, so a Linux-style init works. Whether the KP firmware touches them is not known |
| bridge words SOFT_RESET 0x200 (bit 0 RSTX), WP_CD_LED_SET 0x210 (bit 2 LED_INV), CR_SET 0x220 (BCLKFREQ 15..8 = clk/4 MHz, TOCLKFREQ 21..16, unit bit 24), CDR_SET 0x230 | the bridge sets what CAPABILITIES reports (base and timeout clock) and the LED/WP polarity | no rows; CAPABILITIES is a constant (base clock 50 MHz, timeout 0x20, SDMA, HS, ADMA2, 3.3/3.0/1.8 V) | missing; the constant stands in for CR_SET |
| interrupt | one IRQ, INT_SIGNAL_ENABLE masks | Python model stores INT_SIGNAL_ENABLE but raises no SD IRQ (polling drivers only) | missing |
| caps quirks NO_ENDATTR_IN_NOPDESC, SUPPORT_SINGLE, PRESET_VALUE_BROKEN | ADMA2 last descriptor has no END, single-block ok, presets unusable | ADMA2 loop stops on END or when data runs out; presets absent | matches |
| CMD11 / UHS | soft voltage switch via IO_CONTROL2 | card times out on CMD11, the driver falls back to 3.3 V | consistent |

## What Linux confirms for us

- The CSIO/UART shared USIO layout, the FCR bit positions for FTIE/FDRQ and FBYTE high = RX count (used by the AF sensor link).
- Timer register bits, down-counting, the one-shot / periodic / UF-ack protocol, and that the clock-select field starts at "divide by 2" (our 27 MHz >> 2*CSL table).
- Standard SDHCI with the internal-clock handshake as the first thing a reset needs.

`docs/mmio.md` rows for these blocks are correct; no change made.
