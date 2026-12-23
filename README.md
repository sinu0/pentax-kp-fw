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
./kp card SD --mode launcher --mods     # the launcher, the apps, the USB agent and the runtime mods (MODS.INI)
```

Put the card in and switch the camera on normally. Hold **GREEN + INFO** to open the launcher, which lists:

- brightness waveform and tone curve in live view;
- Star AF and star FWHM;
- fine focus and focus stacking;
- MJPEG video up to 3K with sound, 720p100 slow motion, pre-record and a clip on movement;
- a time-lapse whose exposure follows the light from day to night;
- a long exposure from live-view frames, without an ND filter or shutter wear;
- star trails, star stacks, HDR, less noise, focus stacks, graduated ND and an astro look from the DNG shots on the card;
- a picture whenever something moves;
- subject tracking in live view;
- USER mode banks;
- a Scripts tab for your own `C:\script\*.TTL` files (`docs/launcher-menu-plan.md`);
- Doom.

Keys, files and settings of every app: `docs/apps.md`.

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

The camera photo `emu/kp/kp_body.jpg` is not under the GPL: [Rückseite Pentax KP](https://commons.wikimedia.org/wiki/File:2017123010_Rueckseite_Pentax_KP_2017.jpg) by VSchagow, [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0), cropped, straightened and made smaller here; this version has the same licence.
