# Mods: from a small Python file to a verified update file (fw 1.31)

There are two kinds, and this file has both:

- **Runtime mods** are switched in RAM from the launcher, Studio or `MODS.INI`; nothing is flashed. They are what is used on the KP. List with values: [apps](apps.md), "Mods"; how they work: "Safe mode" and "Live switching" below; code: the table `g_mods` in `mods/assets/kphb/patcher.c`.
- **Flash mods** (`mods/*.py`, the next sections) are built into an update file. None has ever been flashed.

A mod is one file in `mods/`. `tools/kpmod.py` applies mods to the original firmware, rebuilds the update file and checks the result in the emulator. **It never touches the camera.** Flashing is a manual step by the owner (last section).

```sh
.venv/bin/python -I tools/kpmod.py list
.venv/bin/python -I tools/kpmod.py build bitrate_x1_5 no_25min_limit --out /tmp/kp.bin   # about 40 s
.venv/bin/python -I tools/kpmod.py verify /tmp/kp.bin                                    # about 7 s
.venv/bin/python -I tests/test_kpmod.py                                                  # about 1.5 min
```

`build` writes the firmware file and a manifest next to it (`/tmp/kp.bin.txt`). It writes nothing if any check fails.

## Shipped mods

| Mod | What it does | Its `verify(emu)` runs |
|---|---|---|
| `bitrate_x1_5` | Three `movw` bases × 1.5: 1080p30 ★★★ 21 → 31.5 Mbit/s. Clips shorten in proportion (`docs/bitrate.md`) | the firmware's `GetTargetBitRate`/`GetMaxBitRate` for all 60 modes, and the path into the encoder's parameter block |
| `no_25min_limit` | Both 1500 s literals become 0x7FFFFFFF | the clip-budget function and the per-GOP runtime check, for all 60 modes |
| `startup_screen` | Replaces `A:\Jpeg\StartUp.jpg` with `mods/assets/startup.jpg` | the firmware's `JpegDecoder::Create` and `LoadEncodedJpegData` on a fake file system |
| `icon_example` | Icon 2 with yellow letters, from `mods/assets/icon_0002.png` | the firmware's `IconDecode` on the rebuilt `Icon.bin` |
| `movie_af_speed` | Movie contrast-AF search cap 800 → 1250 pulses/s: four rows of table 0x40aaa73c and the two `movw r5, #1250` defaults; the D FA 28-105 row stays at 500 (`docs/af.md`, proposal 1) | the firmware's `ContrastAfLensInfo` movie getters for every listed lens and an unlisted one, and `ContrastAfService`'s search speed in movie mode |
| `movie_af_wobble` | Movie AF-C wobble step × 0.75 (float 1275.0 → 956.0): less focus breathing, less reliable direction in low contrast (`docs/af.md`, proposal 2); classic-wobble lenses only, the scan-engine step is 0.012 at 0x40921cc4 (`docs/af.md`, `Wobbling` states) | the firmware's `Wobbling` step calculation at f/2.8 and f/5.6 |
| `zebra` | Live-view and movie highlight alert at luma > 235 instead of 254: the two `ldrb r2` that load the threshold in `LiveViewMode` become `movw r2, #235`; playback keeps 254. Turn on Highlight Alert in the menu as before (`docs/features.md`, item 1) | the firmware's `LiveViewMode` event 7 through `ScreenControl` and both screen controllers, checking the alarm registers of HDMI and LCD |
| `lv_af_speed` | Still live-view contrast AF, screw-drive speed cap 7000 → 9000 pulses/s (`docs/af.md`, proposal 3) | the firmware's search speed for a body-driven lens |
| `afc_sensitivity` | AF.C reacts sooner: hold times 200 / 400 / 600 ms and lower movement thresholds (level 5; the levels are in the file) | the CC's `SetHoldTime` and the movement thresholds |
| `focus_limiter` | Limits how far contrast AF searches, for every lens | the firmware's search range for lens-driven and body-driven focus |
| `astrotracer_type2` | AstroTracer at half speed | `Orbit_calc`: 120 s at half speed gives the sensor shift of 60 s |
| `custom_image_satobi` | *Satobi* look in the *Radiant* slot | `ColorMatrixService`'s coefficients for *Radiant* |
| `k3iii_mono` | Black and white look in the *Muted* slot | `ColorMatrixService`'s coefficients: three equal rows |
| `crop_mode` | The 4:3 L crop becomes a 1.7x crop (3520 x 2352) | the firmware's picture size for 4:3, 3:2 and 1:1 |
| `dump` | Read-only dump and the KPHB loader (`docs/stage4-stage6.md`) | see there |

`kpmod.py list` prints the present list.

## Writing a mod

Add `mods/<name>.py`. The first docstring line is what `list` shows.

```python
"""Movie bitrate ★★★ 21 -> 25 Mbit/s at 1080p30."""
from emu.armenc import movw
from emu.targets import bitrate

ADDR = 0x409AAA2C  # movw r4, #21000


def apply(fw):
    fw.patch(ADDR, movw(4, 21000), movw(4, 25000))


def verify(emu):
    assert bitrate.rates(bitrate.make_emu(emu=emu))[0, 1, 30][0] == 25000
```

`apply(fw)` may use:

| Call | Meaning |
|---|---|
| `fw.patch(addr, old, new)` | Replace bytes at a virtual address of `main.bin` (file offset + 0x40000000). Fails unless the bytes there equal `old`, so a mod written for 1.31 cannot corrupt another version. `old` and `new` have the same length. |
| `fw.icon(id, png)` | Replace a UI icon with a PNG of the same size. `Icon.bin` and its index table are rebuilt once, after all mods. PNG rules: `docs/icons.md`. |
| `fw.resource(name, path_or_bytes)` | Replace an existing `A:\` file. Size limits below. |
| `fw.read(name)`, `fw.main` | Read a resource, or `main.bin` as it is now. |

`verify(emu)` is optional but a mod without it is reported as "NOT checked". It gets a fresh `Emu` loaded with the **rebuilt** `main.bin` (API: `docs/emu-plan.md`, section 4), with `emu.fw` for the rebuilt resources. It should call the firmware function the mod changes and `assert` the new behaviour. A good `verify` fails on the original firmware; all shipped ones do.

The tool stops with an error when:
- two mods patch overlapping bytes, or replace the same icon or resource;
- a mod names a resource that does not exist, or one outside `A:\` (the user update only writes `A:\` files);
- a resource is over its limit, or the rebuilt `Icon.bin` does not fit.

There is no `fw.subcpu_patch`. The packer could carry it, but nothing here can check RX113 code, and that chip controls power.

### Resource size limits

| Resource | Limit | Source |
|---|---|---|
| `A:\Icon\Icon.bin` | 1177619 bytes | `IconDecoder` buffer literal at 0x4099c9a4 (`docs/icons.md`) |
| `A:\Jpeg\*.jpg` | 142955 bytes (0x22e6b) | `JpegDecoder::Create` 0x408f0d60 allocates the u32 at 0x40d96aa0 + 0x90 for the file, and `LoadEncodedJpegData` 0x408f1164 reads the whole file into it with no size check. The value is the size of `Direct.jpg`, the largest of the five. |
| any other `A:\` file | its original size | the loader has not been read; raise the limit in `Firmware.resource` once it has |

The `A:\Jpeg` images must stay 720x480, baseline, 4:2:0: the path table at 0x40d96a78 carries 720x480 per file, and the output buffer is 720 × 480 × 1.5 bytes. `startup_screen` compares the new file's frame header, Huffman tables and scan header with the original's and refuses a difference.

## What `build` does

1. Checks that `download/fwdc232b.bin` is firmware 1.31 (sha256) and unpacks it to a temporary directory.
2. Calls `apply(fw)` of each mod, in the order given.
3. Rebuilds `Icon.bin` if a mod replaced an icon.
4. `pfw.pack`: copies the original compressed blocks wherever the data and its 8 KB back-reference window are unchanged, re-encodes only the rest (the manifest records `blocks N reused M encoded`), and fixes sizes and sums.
5. Runs the checks below on the packed bytes.
6. Writes the file and the manifest.

`verify NEWFW` repeats step 5 on an existing file. It first compares the file with the sha256 in its manifest.

The manifest lists the mods, every patched range (`patch <address> <length> <mod>`), every replaced resource (`resource <name> <old size> <new size> <mod>`) and the sha256 of the file.

## What is checked

| Check | How |
|---|---|
| The file is a valid update | `pfw.check`: every region decodes with our decoder, header sizes and sums match the data, and all the rules of the camera's updater hold (`docs/fw-format.md`) |
| The camera's updater accepts it | `tests/test_kpmod.py` runs the camera's own validation routine (0x405f6ae4) on the all-mods file |
| Nothing else changed | The file is unpacked again and compared with firmware 1.31. `main.bin` may differ only inside the manifest's patch ranges, resources only where the manifest says. The sub-CPU image, the footer and all header words except three main-stream sizes and sums must be identical. |
| The image still starts | The emulator loads the new `main.bin`, runs the C runtime init and static constructors, then the core selftest (printf, assert, a debug command) |
| Icons that were not replaced | The firmware's `IconDecode` gives the original pixels for each of them (their offsets move when one icon changes) |
| Each mod's effect | Its `verify(emu)` |

## What is not checked

Read this before flashing.

- **No rebuilt file has ever been flashed.** Everything above is the emulator and our own tools.
- **The boot loader's decoder.** The camera's updater copies the main LZ stream to NAND without decoding it. The loader that decodes it at boot is not in the update file. The packer copies Pentax's own blocks wherever it can, so only the few blocks around a patch come from our encoder (5 of 811 with the first four sample mods). Those blocks are valid for our decoder but have never been through the real one.
- **Header word 0x38** is unknown and kept as it was. The updater never reads it (`docs/fw-format.md`).
- **Hardware stages.** The emulator runs single functions. It does not run the JPEG decoder, the Huffman stage of the icon decoder, the H.264 encoder, or anything on the screen. So:
  - the start-up JPEG is only known to load into its buffer and to have the same headers as the original;
  - a higher bitrate is known to reach the encoder's parameters, not to be sustained (`docs/bitrate.md`, Risks);
  - nobody has seen a replaced icon on the LCD.
- **Free space on the camera's `A:` drive.** When the `A:\` files grow in total, `build` prints a note and puts it in the manifest. All shipped mods together add 1422 bytes. How the updater behaves when the drive is full has not been read.
- **Heat.** The 25-minute cap may protect the body. The thermal stop has not been found.
- **The whole system.** A patch that is right in one function can still break a caller that the mod's `verify` does not run.

## Safe mode (runtime mods from `MODS.INI`, RAM loader)

The flashed mods above have no safe mode. The runtime mods that `patcher.kphb` applies at boot from `C:\KPHB\MODS.INI` (launcher card, `./kp card --mode launcher --mods`) have one: a camera whose mods hang it at boot starts without them at the next power-on, with no PC.

- **Mark.** The patcher creates the empty file `C:\KPHB\BOOTING` after it reads `MODS.INI` and before it patches anything.
- **Stable start.** `AGENT.KPHB` and `MENU.KPHB` (whichever runs; both try) delete the mark 5 s after the GUI first has a mode (the menu 6 s) (259 or 1, the status screen; 2 or 3 with the lever in LV or movie), as long as the agent caught no fault in that time. A caught fault keeps the mark, and one caught later (the blue screen) writes it again and says so (`[CRASH] mods off at the next start`), so a mod that faults is off at the next boot and back on at the one after.
- **Mark found at boot.** The previous boot did not reach the stable start. The patcher applies no `MODS.INI` line, writes `SAFE MODE: previous boot did not finish (C:\KPHB\BOOTING found); mods off` to `PATCHER.LOG` and the UART, puts `SAFE MODE` in the status screen's debug banner, and deletes the mark. The boot after that tries the mods again (decision #39). To turn off a mod that hangs every boot, use one of those safe boots: menu (GREEN+INFO), Mods tab, untick it, Save. A mod can still be switched on live in a safe boot.
- **When it is off.** No mark is written without `MODS.INI` (the loader does not start the patcher), with the flash loader (`api->shared` is 0), or with neither `AGENT.KPHB` nor `MENU.KPHB` on the card (nothing would clear it).
- **Costs.** Switching the camera off, or pulling the battery, within ~5 s of the status screen makes the next boot a safe one (once). Per boot: one empty file created and one deleted in `C:\KPHB`; firmware files are never touched.
- **Not covered.** A hang caused by the agent, the menu or an app (they still load in safe mode), and a hang without a caught fault that comes later than 5 s after the GUI is up.

Test: `tests/test_qemu_safe_mode.py` (three boots: mark made and cleared by the agent; leftover mark -> safe mode; no agent -> cleared by the menu).

## Mods in the crash record

The blue screen and `CRASH.TXT` of `AGENT.KPHB` say which runtime mods are on at the moment of the fault: `mods on: <MODS.INI keys whose words are in RAM>`, `mods: none`, or `mods: none (safe mode)`. When the faulting PC lies in a word one of them patched, a line `pc is in words patched by mod <key>` follows (a fault a mod causes elsewhere is not named; `patch32=` lines are all called `patch32`).

The patcher keeps the keys and patched addresses in its own memory (`kphb_modrec_t`, `kphb_mods.h`); the agent finds it through the loader's module table and builds the text when the fault is caught, so a mod switched live a moment before is in it. Nothing is read from the card: a `PATCHER.LOG` of an earlier boot cannot leak in. Not covered: words changed by hand with `poke32`. `PATCHER.KPHB`, `AGENT.KPHB` and `MENU.KPHB` belong to one card sync; an older patcher shows `mods: unknown`.

## Live switching

A mod goes on or off in RAM at once from the launcher's Mods tab, from Prism Studio (Developer, "Mods") and from the agent's `mod` command; `MODS.INI` is only written by "Save for the next start" (`mod save`). There is no daemon task, so nothing runs while no mod is being switched: the patcher's block stays allocated after the boot, and its record carries two functions (`set`, `save`) that the menu and the agent call in their own tasks. Without `MODS.INI` the loader does not start the patcher; the menu or the agent then loads `PATCHER.KPH` when it is first needed.

- **All or none.** Every word is compared with what the mod expects (stock when switching on, the mod's own value when switching off) before anything is written. One mismatch: nothing changes, the state is "failed", and the answer names the address and the value found. The words are written with the core's dispatch locked and read back; a bad read-back puts the old words back. Boot follows the same rule per mod.
- **Caches.** Writes go through the read/write alias; then D-cache clean by line, PL310 clean and invalidate, and 8 KB of `bx lr` stubs run to push the old lines out of the L1 I-cache (user mode cannot do ICIALLU and no firmware SVC does it; `mjpeg.c` does the same on the KP). This reaches the DC core's caches only, not the CC core's.
- **States.** `off`, `on`, `restart` (wanted, but not in RAM: read at start only, or `MODS.INI` was skipped or loaded late), `failed`. "All off" also takes back `patch32=` / `patch16=` lines.
- **Agent.** `mod` lists; `mod KEY VALUE`, `mod KEY off`, `mod off`, `mod save` (`agent.c`; parsed by `tools/mods_ini.py states()` and `studio/web/logic.js parseMods`).

What takes effect live. "QEMU runs it" is an instruction trace of a launcher boot, live view, a half press and a recording start: the patched function runs again after the boot, so a changed word is read. It does not show the effect on a picture.

| Mod | Class | Evidence |
|---|---|---|
| `bitrate_factor_pct` | live, from the next recording | `GetTargetBitRate` 0x409AA9FC; QEMU runs it at each LV entry, movie standby and REC start |
| `no_25min_limit` | live | clip budget `FUN_408e72e8`; QEMU runs it in standby and at REC start. The second place, `StoreUnitData` 0x408E8E50, runs per GOP: from the code only |
| `zebra_high`, `zebra_low` | live, from the next LV entry | QEMU: the LCD alarm register follows both ways. KP 2026-11-27: on -> off seen; off -> on open |
| `movie_af_speed`, `movie_af_wobble_pct` | live | code only: read per call under `ContrastAfService::Perform`; the traced half presses did not reach them |
| `lv_af_speed`, `focus_limit_pulses` | live | `FUN_405ca3b0`, `FUN_405c7ec0`; QEMU runs them in each LV AF |
| `eye_af_side` | live | QEMU: the AF windows change in the same live view (`test_qemu_mods_behaviour.py`) |
| `custom_image_radiant`, `custom_image_mono` | live, from the next picture | KP 2026-11-27: A/B shots differ at once |
| `afc_sensitivity` | unknown | runs on the CC core about every 5 ms, so its I-cache may keep the stock instructions |
| `astrotracer_speed_pct` | unknown | CC core as well; not reached in QEMU |
| `crop_43_mode` | unknown | `FUN_405074b4` runs at each LV entry, but the KP's menu offers no 4:3, so an effect was never seen |
| `usb_normal` | needs restart | two words that depend on each other, read when the USB order is chosen. On a launcher boot a plug reaches neither path (`docs/usb-live.md`), so there it may do nothing even after a restart |
| `debug_banner` | needs restart | KP 2026-11-27: the label is built at boot, a live change did not show |

"Unknown" mods do change in RAM and show as `on ?` (Studio: "on, effect not known").

Test: `tests/test_qemu_mods_live.py` (each mod on, off, on, off against the 16 MB image in guest memory, a changed word, all off, crash record, save and reboot, safe boot). QEMU has no caches: that part only the KP can prove.

## Card copy in QEMU

`./kp app --card SD_DIR` boots QEMU with a copy of that card directory (`ext/kp-app/card/sd`, made anew each time; `SD_DIR` is only read) and, when the viewer ends, prints `PATCHER.LOG` and `SOUND.LOG` of the card and of the QEMU run side by side; `--check` does a headless boot to the GUI instead of the viewer. Both logs are removed from the copy before the boot. A `BOOTING` mark on the card is copied too, so that run is a safe-mode boot. Test: `tests/test_qemu_app_card.py`.

## Flashing (manual, owner only)

There is **no known recovery** if the camera does not boot afterwards: the updater is part of the main firmware, so a camera with a bad main stream cannot load another file. That likely means a service visit. The tool cannot make this safe; it can only make mistakes less likely.

The updater writes in this order (`docs/fw-format.md`): it validates the file, re-flashes the sub-CPU over serial (always, although the mods do not change it), writes the main stream to NAND with read-back, then writes the `A:\` files. A power loss at any point after validation is dangerous.

The steps are Ricoh's official update procedure, written from memory. Compare them with the current instructions on Ricoh's KP firmware page before you start.

1. Run `kpmod.py verify` on the exact file you are about to copy.
2. Charge the battery fully. The updater refuses a low battery ("Battery NG!").
3. Format an SD card in the camera. Copy the file to the card's root directory as **`fwdc232b.bin`**: the updater opens that name only, and wants exactly 18880016 bytes.
4. Camera off, card in. Hold MENU and switch the camera on.
5. The update screen shows the version on the card. It is still 1.31: the mods do not change it. Select Yes and press OK.
6. Wait for "COMPLETE". Do not switch off, open a door or press anything while it runs.
7. Switch off, remove the card, and delete the file from it (or format the card) before normal use.

To go back, flash the original `download/fwdc232b.bin` the same way. That works only while the camera still boots.

Start with the smallest change. A build with one mod, checked on the camera, tells more than all of them at once.
