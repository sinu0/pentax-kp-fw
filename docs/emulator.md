# The emulator: how to use it

The KP's own firmware 1.31 in QEMU, on a board model of the Milbeaut M-7M. This page is about using it. How it was built: [qemu-plan](qemu-plan.md); device notes: [soc](soc.md) and [mmio](mmio.md).

## Commands

```sh
./kp view [options]              # the camera in the browser, http://127.0.0.1:8765/
./kp app launcher                # with the launcher card, as on a real KP (also doom, hello, patcher)
./kp app --card SD_DIR [--check] # with a copy of your own card; --check: no viewer, compares the logs
./kp studio --emu                # Prism Studio on the emulated camera
./kp run --until 'New Mode Id 1$' --screendump lcd.png    # headless, for scripts
./kp emu-link                    # emulator for ./kp usb --emu SOCKET ...
./kp build                       # rebuild QEMU after a change in qemu/ (./kp does it by itself when needed)
```

| Option | `view` | `run` | |
|---|---|---|---|
| `--lens none\|ka\|kaf\|file:PHOTO` | x | x | lens contacts; `file:` takes the lens data from a KP photo |
| `--dial P\|Av\|M\|...`, `--sfd 0..7` | x | x | mode dial and smart function dial at the start |
| `--sdcard DIR\|IMG` | x | x | the SD card. A folder is used in place: pictures land in it |
| `--adjust DIR` | x | x | the factory calibration from a `CAMERA=>SD` backup. `view` takes `camera-backup/` by itself; `none` leaves it out |
| `--window` | x | x | QEMU's own window |
| `--single` | x | x | one host thread instead of one per core |
| `--root DIR`, `--qemu-arg ARG` | x | x | other unpacked firmware; extra QEMU arguments |
| `--port N`, `--media-dir DIR`, `--machine NAME` | x | | web port; folder of live-view sources and uploads; `kp-devtest` has only the screen and keys |
| `--until REGEX`, `--after MS`, `--ms N`, `--regs`, `--screendump FILE` | | x | when to stop, and what to save then |
| `--photo PICTURE` | | x | the picture that a shot gives |

## Keys in the viewer

| Key | Button | Key | Button |
|---|---|---|---|
| M | MENU | Space | half press |
| I | INFO | S, Shift+Enter | shutter |
| Arrows, Enter | D-pad, OK | A | AF/AE-L |
| P | playback | R | RAW/Fx1 |
| L | live view | G | GREEN |
| Backspace | erase | | |

The buttons and dials of the camera on the page work with the mouse. The live-view source is a picture, a video or a webcam: choose it in the list, type a path or upload a file.

## The scene and the hardware, set while it runs

QOM properties, set through QMP (`qom-set`; in a test `q.qom_set(path, name, value)`). Studio `--emu` has the first four as sliders.

| Path | Property | Value |
|---|---|---|
| `/machine` | `scene-ev` | brightness of the scene, EV at ISO 100, normally 10 |
| `/machine` | `temp-c` | temperature of the camera, -40..125 °C, normally 25 |
| `/machine` | `level` | the accelerometer, `"X,Y,Z"` in milli-g |
| `/machine/kp-af` | `target` | where the subject is in focus, in lens pulses |
| `/machine/kp-af` | `target-speed` | a moving subject, for AF.C |
| `/machine/kp-af` | `rmax`, `backlash`, `depth`, `range` | the focus motor: speed, play, depth of field, end stops |
| `/machine` | `sensor-seed` | other than 0: stills follow the exposure and RAWs have sensor noise and hot pixels ([qemu-raw](qemu-raw.md)) |
| `/machine/kp-framesrc` | `source`, `sources`, `error` | the live-view source; the ones found; why one failed |
| `/machine/kp-framesrc` | `faces` | faces and eyes for the face detection, `"x,y,w,h[,eye 1,eye 2];..."` in fractions of the picture ([features](features.md)) |
| `/machine/kp-files` | `free-kb` | free space on the card |
| `/machine/kp-keys` | `keys`, `dial`, `sfd`, `turn-fd`, `turn-rd`, `turn-sd`, `lens`, `door-open` | buttons, dials, lens and card door |

Machine options, set at the start: `-machine kp,boot-nand=on` boots from a NAND file, `photo=PICTURE` is what a shot gives, `turbo=K` runs guest time faster (tests only).

## Environment variables

| Variable | |
|---|---|
| `KP_QEMU` | another `qemu-system-arm` than `ext/qemu/build/` |
| `KP_QEMU_SRC` | another checkout for `tools/qemu/build.sh` to build |
| `KP_AUDIODEV` | `pipewire`, `pa` or `alsa` to hear the camera; normally silent |
| `KP_ADJUST` | the folder with the factory calibration, as `--adjust` |
| `KP_EMU_LINK_DIR` | folder of `./kp emu-link`'s card and sockets; must be short, a socket path has about 107 letters at most |
| `KP_AF_LOG` | the autofocus log from the start |
| `KP_FRAME_TIMING=1` | for Studio's server: times of slow frames |
| `KP_TURBO`, `QEMU_BOOT_RUNS` | tests: how much faster guest time runs; how often the boot test starts |

## What works

Boot, menus, status screen, keys and dials; JPEG, DNG, PEF and RAW+ shots; playback and its zoom; live view; phase AF (AF.S, AF.C) and contrast AF; metering; movie recording to a MOV and its playback, with sound; faces given by hand; the USB link; auto power-off and wake; the loader, all apps and the runtime mods.

## What does not, or not as on the camera

- 1080i recording, and the 25 min / 4 GB limits of a clip are not tested ([movie-qemu-plan](movie-qemu-plan.md)).
- The camera's own RAW development ([qemu-raw](qemu-raw.md)).
- Faces are not found in the picture; they are given.
- White balance has no colour data in live view, so AWB is not checkable.
- Battery: always on DC.
- Caches: code patched in RAM always takes effect. On the KP the instruction cache may keep the old code.
- Speed: QEMU counts instructions, not memory or card time. Seconds per picture have to be measured on the KP.
- Under a heavy load on the computer live-view AF can end out of focus.

## Tests

`./kp test quick` runs six tests in about a minute (boot, launcher, agent, hostlink, patcher, mods). `./kp test NAME` runs those with NAME in their name, `./kp test qemu` every QEMU test, `./kp test` everything. Logs are in `ext/<test>.log`, the table in `ext/test-report.txt`. `-j N` sets how many run at once; a test that fails beside others is run again alone (`ok*`). By default some waits run faster (turbo); `--no-turbo` is real time and is worth a run before a merge. `./kp setup` has to have run first.
