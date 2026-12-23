# Pentax KP firmware 1.31: emulator, apps and Prism Studio

New features for the Pentax KP camera, made by studying its firmware. Unofficial, and **nothing is flashed to the camera**.

![Prism Studio with the emulated KP in live view: focus peaking, thirds, waveform](docs/img/manual/studio-assist.jpg)

| Part | What it is | You need |
|---|---|---|
| **Prism Studio** | Control the camera from a browser over USB: live view with exposure and focus aids, camera settings, focus stacks, HDR, time-lapse, a photo library | [Rust](https://rustup.rs); the camera is optional |
| **Apps on the SD card** | A menu on the camera with 22 apps (video up to 3K, slow motion, star stacks, focus stacks, Doom) and small changes to the camera's behaviour, such as a higher movie bitrate | a KP with firmware 1.31, an SD card |
| **Emulator** | The KP's real firmware running on your computer: menus, live view, autofocus, shots, movies | the official firmware file |

| The launcher on the camera | Brightness waveform in live view | Video presets up to 3K and 200 fps |
|---|---|---|
| ![The launcher's list of apps](docs/img/manual/launcher-apps.png) | ![A waveform box over live view](docs/img/manual/lv-waveform.png) | ![The presets of MJPEG Video](docs/img/manual/mjpeg-list.png) |
| **The camera's own menu in the emulator** | **A time-lapse that follows the light** | **Doom** |
| ![menu](docs/img/l2-m4-menu.png) | ![Time-lapse on the status screen](docs/img/manual/time-lapse.png) | ![doom](docs/img/doom-e1m1.png) |

## Before you use it on a camera

- The apps run in the camera's memory only. Switch it off, take the card out, and they are gone.
- One thing stays: a developer setting that you turn on once, with the camera's own built-in function ([step 1](#on-a-real-pentax-kp)). It puts a small *DebugMode* label on the screen.
- If the camera hangs, take the battery out.
- **Never press OK on `LENS CPU FWUP`** in the camera's Development Menu 5: that writes to the lens.
- Many of the apps have only run in the emulator so far. What was tried on a real KP is in the [handoff](docs/handoff.md).

Use it at your own risk. Not affiliated with Ricoh Imaging; Pentax is their trademark. There are no Ricoh firmware files here: you download the official update yourself.

## Quick look, without a camera

Prism Studio with made-up pictures. It needs only Rust, not the setup below:

```sh
git clone https://github.com/sinu0/pentax-kp-fw && cd pentax-kp-fw
./kp studio --demo        # then open http://127.0.0.1:8732/
```

## Setup

For everything else, on Linux:

1. Download **PENTAX KP firmware 1.31** from Ricoh Imaging's support site and put `kp_v131.zip` in a folder `download/` here.
2. Run `./kp setup`. It checks the file, unpacks it and builds the emulator. If a program is missing, it prints the command that installs it; then run it again.

## Emulator

```sh
./kp view --lens kaf      # the camera with a lens on: http://127.0.0.1:8765/
./kp app launcher         # the same with the app card in it
./kp studio --emu         # Prism Studio connected to it: http://127.0.0.1:8732/
```

Click the buttons on the page, or use the keys: arrows and Enter, **M** menu, **I** info, **P** playback, **L** live view, **Space** half press, **S** shutter, **G** GREEN, **R** RAW.

All keys and options, and what does not work: [emulator guide](docs/emulator.md).

## On a real Pentax KP

Do the setup first. `SD` below is the folder where your card is mounted (FAT32 or exFAT).

**1. Once per camera: allow programs from the card**

```sh
./kp card SD --enable-script-mode
```

Unmount the card. Take the battery out, put the card in and leave the **card door open**, set the power switch to ON, then put the battery in. The camera saves the setting and switches off. ([Details](docs/developers-mode.md))

**2. Make the app card**

```sh
./kp card SD --mode launcher           # add --mods to also switch on a first set of camera changes at every start
```

**3. Open the launcher**

Put the card in, close the door, switch the camera on and hold the **AF mode button and INFO** (or GREEN + INFO). INFO changes the tab, the arrows choose, OK starts, the AF mode button opens the settings of an app.

| Group | Apps |
|---|---|
| Video | MJPEG Video (up to 3K, slow motion, pre-record), Live ND, LV waveform, Tone Curve |
| Shooting | Fine Focus and Stack, Motion Shot, Time-lapse, LV Tracker, Fx While Pressed, AF Point H/V, USER Mode BOX |
| Darkroom | Trails ND HDR Focus, Grad ND, Astro Process: these work on DNG shots already on the card |
| Stars | Star FWHM, Star AF, AstroTracer T3 |
| Other | USB connect, Firmware log, State snapshot, Hello, Doom |

The *Mods* tab changes the camera itself while it runs: movie bitrate, the 25-minute limit, zebra, autofocus speed, image looks and more.

What each app and mod does, with keys and settings: [apps guide](docs/apps.md).

Doom is on the card only if you put the free Doom shareware file at `ext/dl/doom1.wad` before step 2.

**4. Connect Prism Studio** (optional)

Start the camera with the app card in it, plug in the USB cable, then:

```sh
./kp studio --allow-shoot              # http://127.0.0.1:8732/; without --allow-shoot it cannot release the shutter
```

How to use it: [Studio guide](docs/studio.md). The same connection from the command line, for example `./kp usb info`: [USB tool](docs/usb-tool.md).

## Documentation

| For | Read |
|---|---|
| Using it | [Apps](docs/apps.md) · [Prism Studio](docs/studio.md) · [Emulator](docs/emulator.md) · [USB tool](docs/usb-tool.md) · [Files on the card](docs/card.md) |
| Working on it | [Current state and open tasks](docs/handoff.md) · [Firmware mods](docs/mods.md) · [Studio HTTP API](docs/kp-studio-api.md) · [Every document](docs/index.md) · [Rules for AI agents](CLAUDE.md), which did much of this work |

## Development

```sh
./kp test quick           # about 1 minute: start, launcher, USB agent, every mod
./kp test                 # everything, 118 tests, 20 minutes or more
```

- The apps are in `mods/assets/kphb/`, ready built; to change them you need `clang` and `ld.lld`.
- `doom.kphb` is built from [doomgeneric](https://github.com/ozkl/doomgeneric): clone it into `ext/doomgeneric`, then `python mods/assets/kphb/doom/build_doom.py`.
- Developing RAW files in Studio needs `dcraw_emu` (LibRaw).
- `docs/mods.md` also describes mods that go into a firmware update file. None has ever been flashed.

## License

GPL-2.0 ([LICENSE](LICENSE)), like QEMU, on which the emulator is built, and doomgeneric.
