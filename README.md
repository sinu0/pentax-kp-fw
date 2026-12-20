# Pentax KP firmware 1.31: emulator, apps and Prism Studio

Unofficial reverse engineering of the Pentax KP (firmware 1.31). Three parts:

- **Emulator.** The KP's own firmware boots in QEMU, using our board model of the Milbeaut SoC and its devices. It covers the menus, live view, shooting to the SD card and the USB link.
- **Zero-flash apps.** Programs load from the SD card into RAM on a stock camera: a launcher menu, live-view tools, MJPEG video and Doom. Nothing is flashed and the firmware is not modified. After power-off the camera is stock again.
- **Prism Studio.** A web app for tethered shooting over USB, for both the real camera and the emulator. It has live view with overlays, focus aids, exposure control, automations (focus stacking, HDR and others) and a photo library.

![Prism Studio with the emulated KP in live view](docs/img/studio-liveview.jpg)

| The camera menu in the emulator | Doom on the KP | Zebra mod in live view |
|---|---|---|
| ![menu](docs/img/l2-m4-menu.png) | ![doom](docs/img/doom-e1m1.png) | ![zebra](docs/img/zebra-mod.png) |

> Not affiliated with Ricoh Imaging. Pentax is a trademark of Ricoh Imaging. This repository holds no Ricoh firmware or other
> Ricoh files: you download the official update file yourself. Use at your own risk.

## 1. Setup (Linux)

1. Download the official **PENTAX KP firmware 1.31** from Ricoh Imaging's support site.
2. Put `kp_v131.zip` (or the `fwdc232b.bin` inside it) in `download/`.
3. Run setup:

```sh
./kp setup        # checks host tools, makes .venv, unpacks the firmware, builds QEMU (re-runnable)
```

Setup checks the SHA-256 of the firmware file. If something is missing, it prints the `pacman` or `apt` line that installs it.

To build Prism Studio you need Rust (`cargo`). The web apps need nothing extra.

## 2. The emulator

```sh
./kp view                 # the camera in the browser: http://127.0.0.1:8765/
./kp studio --emu         # Prism Studio connected to the emulated camera: http://127.0.0.1:8732/
./kp studio --demo        # Prism Studio without any camera
```

In `./kp view`, click the buttons or use the keyboard:

| Key | Button |
|---|---|
| M | MENU |
| I | INFO |
| Arrows, Enter | D-pad, OK |
| P | Playback |
| L | Live view |
| Space | Half press |
| S | Shutter |

Options:

- `--lens kaf` attaches a lens.
- `--dial M` sets the mode dial.
- `--sdcard DIR` uses a folder as the SD card.

## 3. On a real Pentax KP

You need firmware **1.31**, an SD card (FAT32 or exFAT) and a USB cable. Mount the card on your computer; below it is `SD`.

**Once per camera: turn on script mode.** This uses the camera's built-in developer mode.

1. Make the unlock card:

   ```sh
   ./kp card SD --enable-script-mode
   ```

2. Do a cold boot with the card door open:
   1. Remove the battery.
   2. Insert the card and leave the card door **open**.
   3. Set the power switch to ON.
   4. Insert the battery.

The camera saves its own "script mode" setting and switches off. It is a camera setting written by Ricoh's firmware; these tools never write to the camera's flash memory. Details are in `docs/developers-mode.md`.

**Each time: the app card.**

```sh
./kp card SD --mode launcher            # the launcher, the apps, the USB agent; runtime mods off (switch in the menu, or --mods)
```

**Launcher (KPx v0.33) keys:** GREEN + AF (AF/AE-L; settings › hotkey: Fx1, Fx2, Fx3 = +/- or MENU) opens it with the tab bar selected: **LEFT/RIGHT change the tab**, DOWN or OK go into the list, UP from the first row goes back to the tab bar, INFO is the next tab. In the list: OK runs or toggles, LEFT/RIGHT change a value; every change is written to the card at once. MENU, ERASE or a half-press of the shutter close it. The bottom third of the screen is a console: what the selected row does, and the last result. The tabs: **looks** (look set, strength, 3D LUTs), **info** (the look of each Custom Image preset with a description, board, key tester; only to read), **mods** (apps and runtime mods by topic: live view, focus & AF, astro, movie, image, tools) and **settings** (menu theme, mods at boot, the DebugMode label on/off, USB: LEFT/RIGHT stock or debug at the next start, OK connects now). Apps and mods that drive the hardware show a red "Untested!" cancel/ok box first. A **crash** tab shows only while `KPHB/CRASH.TXT` has a record. Rows tagged *restart* are runtime mods: they apply at the next start, with mods at boot on. `APPS.INI` puts an app under a topic with `cat=live|focus|astro|movie|image|tools|settings` (without it: overlays under live view, the rest under tools).

**Film looks and 3D LUTs (optional).** The agent loads one film look per Custom Image preset, and optionally a residual 3D LUT on stills (looks tab, "3D LUTs", or `KPHB/LUT.OFF`; about 4.4 s extra per shot). The about tab lists which film each preset has. Looks need Shadow Correction on. Launcher cards get them when `ext/films/KPHB/` exists (`LOOK.BIN`, `FILMS.TXT`, `FILMS/`); no film or LUT data is part of this repository. The generator is `tools/kpfilms.py` in [KP-FW](https://github.com/t6n55-bot/KP-FW). `--films DIR` takes another set.

**Look sets and strength (tried in QEMU only, not yet on a camera).** Looks tab, row 1 "Look set": `pentax` (the camera's own), `film` (`KPHB/FILMS` + `LOOK.BIN`), `modern`, `adobe` or `pentax kf` (folders `KPHB/MODERN`, `ADOBE`, `KF`); only sets present on the card are offered. Row 2 "Strength" (0 to 100 %) blends every stage from stock. The choice is kept in `KPHB/STYLE.CFG` (`<set> <strength>`; no file = `film 100`); a card that gets a `MODERN` folder for the first time starts with `modern 70`. Re-select the Custom Image after a change. The agent command is `style [stock|film|modern|adobe|kf [0..100]]`. No look data is part of this repository: `tools/build_looks.py` in KP-FW makes every set from your own files.

**Menu theme.** Settings tab, first row: electric mint, baby pink, plasma blue, signal yellow, midnight, or mixed (looks blue, mods mint, settings yellow, crash pink); kept in `KPHB/THEME.CFG`. `./kp card` gives a card without one at random (all but midnight). An older card with `KPHB/NEON.ON` and no theme file gets midnight, the look that file used to pick.

Put the card in and switch the camera on normally. Hold **GREEN + AF** (AF/AE-L, or the button chosen in settings › hotkey) to open the launcher, which lists:

- live-view histogram, zebra and tone curve;
- Star AF and star FWHM;
- fine focus and focus stacking;
- MJPEG video up to 3K, with 720p100 slow motion;
- subject tracking in live view;
- USER mode banks;
- Doom.

Without a card the camera starts stock.

Doom also needs these:
- the shareware `DOOM1.WAD` in `ext/dl/doom1.wad`;
- `doom.kphb`, built with `python mods/assets/kphb/doom/build_doom.py` from [doomgeneric](https://github.com/ozkl/doomgeneric) (GPL-2.0), cloned into `ext/doomgeneric`.

**Prism Studio on the camera.**

1. Connect the camera with the USB cable. The camera must boot from the launcher card: its agent switches USB to PTP.
2. Start Studio:

   ```sh
   ./kp studio                  # http://127.0.0.1:8732/  (add --allow-shoot to let Studio release the shutter)
   ./kp usb info                # the same link from the command line: ls, get, put, sync, do "press menu"
   ```

**Safety:**
- Nothing here flashes the camera.
- A hang is cured by removing the battery.
- Do **not** press OK on Development Menu5 `LENS CPU FWUP`: it flashes the lens CPU.

## 4. Tests

```sh
./kp test quick           # boot, launcher, agent, patcher and every mod on/off, about 1 minute
./kp test qemu            # the whole QEMU suite, about 5 minutes
```

## More

- `docs/index.md` has every document in one line.
- `docs/handoff.md` has the current state and open tasks.
- `docs/kp-studio-api.md` describes the Studio HTTP API.
- `docs/mods.md` covers firmware mods. They build a modified update file and verify it in the emulator, but flashing is left to you, at your own risk.
- `CLAUDE.md` holds the rules for the AI agents that did much of this work.

## License

GPL-2.0 (`LICENSE`), the same as QEMU, on which the emulator board in `qemu/` is built.
