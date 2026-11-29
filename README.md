# Pentax KP firmware 1.31: emulator and tools

Reverse engineering of the Pentax KP firmware 1.31: the camera running in an emulator (QEMU, with our board and devices), apps
loaded from the SD card on a stock camera (zero-flash), and firmware mods. Nothing is flashed to a camera by these tools.

## Quick start (Linux)

```sh
./kp setup      # host tools check, .venv, firmware unpack, QEMU build (first time ~1 min, then seconds)
./kp view       # then open http://127.0.0.1:8765/
```

`./kp setup` needs the Ricoh firmware file: download PENTAX KP firmware **1.31** from Ricoh Imaging's support site and save
`kp_v131.zip` (or the `fwdc232b.bin` in it) in `download/`. Setup checks its SHA-256 and says what else is missing (with the
`pacman`/`apt` line to install it). It is safe to run again at any time.

## Commands

| Command | What it does |
|---|---|
| `./kp view [--lens kaf] [--dial M] [--sdcard DIR] [--window]` | The camera in the browser: click the body or use the keyboard (M=MENU, I=INFO, arrows+Enter, P=Playback, L=Live view, S=Shutter, Space=half press). `--window` also opens QEMU's own window. |
| `./kp app launcher` | The launcher menu (hold GREEN+INFO): apps from `C:\KPHB\APPS.INI`, Doom and Hello. Add an app: copy its `.kphb` to `KPHB/APPS/` and add `[Name]`, `bin=`, `desc=` to `APPS.INI` (section order = menu order). |
| `./kp app doom` | Doom on the stock firmware, loaded from the SD card the way the real camera does it (zero-flash). Needs the shareware `DOOM1.WAD` in `ext/dl/doom1.wad`. Also `hello`, `patcher`. The card stays in `ext/kp-app/<app>/sd`. |
| `./kp run --until 'New Mode Id 1$'` | Boot without a viewer, for scripts (`--ms N`, `--screendump FILE.png`, `--lens`, `--dial`). |
| `./kp card SD_DIR --mode doom` | Make an SD card for the **real camera** (`launcher [--mods]`, `dump`, `hello`, `patcher`, `doom`); see below. |
| `./kp usb info\|ls\|get\|put\|logs\|do\|sync` | The **real camera** over the USB cable (camera menu: USB connection = PTP): copy files to and from its card, `sync` the built apps, read `KPHB/*.LOG`, and drive it through the test agent of launcher cards: `./kp usb do "press menu" "sleep 500" "press ok"` (keys go through the firmware's own key emulation; commands in `mods/assets/kphb/agent.c`). |
| `./kp test [NAME\|quick] [-j N]` | Run `tests/test_*NAME*.py`, N at a time (default CPUs/6); logs go to `ext/<test>.log`, the table (test, result, seconds) to `ext/test-report.txt`. `quick`: boot, launcher, agent, hostlink, patcher and every MODS.INI mod on/off in ~20 s; `./kp test qemu`: the whole QEMU suite in ~5 min. Turbo is on by default: in the tests listed in `TURBO` (`tests/run.py`), waits that only wait for a firmware timer (the 1-minute auto power-off, the settle after a boot) run guest time 8-10 times faster; `--no-turbo` runs everything in real time, `--turbo K` sets K. Run `./kp test --no-turbo` regularly (before a merge, at least weekly): turbo starves the firmware a little, so it can hide a timing bug. |
| `./kp build` | Rebuild QEMU (`./kp view` and friends also do it when `qemu/` changed). |

The lower-level tools (`tools/kpemu.py` with its function-level emulator, `tools/pfw.py`, `tools/kpmod.py`) are
described in their own `--help` and in `docs/`.

## On the real camera (zero-flash)

The stock firmware's debug mode runs `C:\script\startup.ttl` from the card, which loads our loader into RAM: no flashing,
no NAND writes. Once per camera: unlock script mode with `./kp card SD_DIR --enable-script-mode` and a cold boot with the
card door open (`docs/developers-mode.md`). After that, `./kp card SD_DIR --mode doom` (or `dump`, `patcher`) makes the app
card. Details and what was verified: `docs/stage4-stage6.md` section 5.

Do not press OK on Development Menu5 `LENS CPU FWUP`: it flashes the lens CPU.

## Where to read next

- `docs/handoff.md`: current state and open tasks
- `docs/index.md`: every doc in one line; `CLAUDE.md`: rules for agents
- `docs/qemu-plan.md`: the QEMU emulator; `docs/soc.md`, `docs/scenarios.md`: device and firmware notes from the retired Python emulator
- `docs/decisions.md`: decisions log; `docs/recovery-plan.md`: before anything is flashed
- `docs/code-map.md`: firmware map and the Ghidra pseudo-C in `unpacked/decomp/` (optional, not needed to run)
