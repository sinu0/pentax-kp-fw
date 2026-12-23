# Pentax KP firmware 1.31: emulator, apps and Prism Studio

Unofficial reverse engineering of the Pentax KP (firmware 1.31). Three parts:

- **Emulator.** The KP's own firmware boots in QEMU, using our board model of the Milbeaut SoC and its devices. It covers the menus, live view, autofocus, JPEG and RAW shots to the SD card, movie recording and playback, and the USB link.
- **Zero-flash apps.** Programs load from the SD card into RAM on a stock camera: a launcher menu, live-view tools, MJPEG video, time-lapse, focus stacks, star stacks, runtime mods and Doom. Nothing is flashed and the firmware is not modified. After power-off the camera is stock again.
- **Prism Studio.** A web app for tethered shooting over USB, for both the real camera and the emulator. It has live view with overlays, focus and exposure aids, camera control, automations (focus stacking and pulls, HDR, time-lapse that follows the light), a photo library with ratings, sessions and export, and a viewer for clients.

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

To build Prism Studio you need Rust (`cargo`); the web pages need no build. Developing RAW files in it also needs `dcraw_emu` (LibRaw). The apps in `mods/assets/kphb/` are in the repository ready built; changing them needs `clang` and `ld.lld`.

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
| A | AF/AE-L |
| G | GREEN |
| R | RAW/Fx1 |
| Backspace | Erase |

Options:

- `--lens kaf` attaches a lens.
- `--dial M` sets the mode dial.
- `--sdcard DIR` uses a folder as the SD card.

The launcher and the apps run there too: `./kp app launcher`. All options, the scene settings (brightness, faces, temperature, moving subject) and what the emulator cannot do: `docs/emulator.md`.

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
- Star AF, star FWHM, and the longest exposure without star trails;
- fine focus and focus stacking;
- MJPEG video up to 3K with sound, 720p100 slow motion, pre-record and a clip on movement;
- a time-lapse whose exposure follows the light from day to night;
- a long exposure from live-view frames, without an ND filter or shutter wear;
- star trails, star stacks, HDR, less noise, focus stacks, graduated ND and an astro look from the DNG shots on the card;
- a picture whenever something moves;
- subject tracking in live view;
- USER mode banks, a setting that changes while a button is held, an AF point for each way the camera is held;
- runtime mods, on and off at once: movie bitrate, no 25-minute limit, zebra, AF speed and AF.C sensitivity, focus limiter, custom image looks and others (`docs/apps.md`, "Mods");
- a Scripts tab for your own `C:\script\*.TTL` files (`docs/launcher-menu-plan.md`);
- Doom.

Keys, files and settings of every app: `docs/apps.md`.

Without a card the camera starts stock.

Doom also needs the shareware `DOOM1.WAD` in `ext/dl/doom1.wad`; without it Doom is left off the card. `doom.kphb` is in the repository. To rebuild it, clone [doomgeneric](https://github.com/ozkl/doomgeneric) (GPL-2.0) into `ext/doomgeneric` and run `python mods/assets/kphb/doom/build_doom.py`.

**Prism Studio on the camera.**

1. Connect the camera with the USB cable. The camera must boot from the launcher card: its agent switches USB to PTP.
2. Start Studio:

   ```sh
   ./kp studio                  # http://127.0.0.1:8732/  (add --allow-shoot to let Studio release the shutter)
   ./kp usb info                # the same link from the command line: ls, get, put, sync, logs, screen, do "press menu"
   ```

How to use Studio: `docs/studio.md`. `./kp usb --help` lists the commands of the USB tool.

**Safety:**
- Nothing here flashes the camera.
- A hang is cured by removing the battery.
- Do **not** press OK on Development Menu5 `LENS CPU FWUP`: it flashes the lens CPU.

## 4. Tests

```sh
./kp test quick           # boot, launcher, agent, patcher and every mod on/off, about 1 minute
./kp test qemu            # the QEMU suite
./kp test                 # everything (117 tests), 20 minutes or more
```

## More

- `docs/index.md` has every document in one line.
- User guides: `docs/apps.md` (the apps on the card), `docs/studio.md` (Prism Studio), `docs/emulator.md`.
- `docs/handoff.md` has the current state and open tasks.
- `docs/kp-studio-api.md` describes the Studio HTTP API.
- `docs/mods.md` covers firmware mods. They build a modified update file and verify it in the emulator, but flashing is left to you, at your own risk.
- `CLAUDE.md` holds the rules for the AI agents that did much of this work.

## License

GPL-2.0 (`LICENSE`), the same as QEMU, on which the emulator board in `qemu/` is built.
