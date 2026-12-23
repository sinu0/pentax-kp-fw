# End-to-end checks on the KP (`./kp e2e`)

Checks of the real Pentax KP that need the owner's hands or eyes, run at milestones: after a deploy (`smoke`), after
work on a part (its group), and before calling a stage done (all). `tools/kp_e2e.py` walks through the cases: each one
says what the owner does, waits for Enter, checks what a program can check and asks y/n for what only eyes can check.
Results go to `ext/e2e/<date>-<time>.md`; the camera log is kept by Studio in `ext/studio-session/<date>/camera.log`.

```
./kp studio --allow-shoot        # first, for every group
./kp e2e --list
./kp e2e smoke                   # after every ./kp usb sync and restart
./kp e2e shoot feed launcher catcher
./kp e2e levers                  # only on the owner's request: lever switching wears the camera
./kp e2e mods                    # one runtime mod at a time, turned on live (no power cycle)
./kp e2e mods:zebra_high         # one mod
```

| group | what | the owner |
|---|---|---|
| smoke | connected, agent up, exception catcher on, AGENT/MENU in RAM = card files (moved to where the agent's `kphb` table says), PATCHER.LOG clean, camera log on disk, exposure read-out | looks at the status screen |
| levers (only when named) | LV and movie through the agent (on the composition adjustment screen, mode 12, the tool presses OK), LV -> movie -> LV with the modules intact, the camera's own lever and MENU afterwards | uses the lever and MENU |
| feed | LV feed HW JPEG >= 30 FPS; HUD in LV, camera OSD outside | watches Studio |
| shoot | shot from the status screen, 3 from LV (MF), 1 from LV with AF | sets MF/AF |
| launcher | KPHB menu, its tabs, the Crash tab | opens and closes the menu |
| catcher | `crashtest`: blue screen, the camera runs on, `CRASH.TXT` | reads the LCD (last: it parks a test task) |
| mods | per mod of the menu's Mods tab (default value): turned on live in RAM with the agent's `mod` command, the path the Mods tab and Studio use (`docs/mods.md` "Live switching"; words read back after, put back at the end of the case; no MODS.INI, no power cycle), then the effect: measured from a file the owner makes with the camera's own controls for `custom_image_mono` (JPEG saturation ~0), `crop_43_mode` (3520x2352), `bitrate_factor_pct` (> 22 Mbit/s, stock top tier 21; the file is kept in `ext/e2e/mods/`), by eye for the rest | makes the file or looks |

The feed and shoot cases share one live view block (entered once, ended by the HUD case or the end of the run): each
entry works the mirror and the shutter.

The patch table (address, stock and mod value of every word) is `tools/mods_patches.json`, written by
`tests/test_qemu_mods_each.py --save` from a QEMU boot with each mod alone; rerun it after a patcher change.
`usb_normal` is not turned on live (it would cut Studio's link); it is boot-tested in QEMU. Two things only the KP
shows: a mod whose value the firmware reads once at boot does nothing live (then it needs the boot path: MODS.INI and
a power cycle), and whether a patched instruction runs in its new form at once: the patcher pushes the old lines out of
the DC core's L1 I-cache, not the CC core's.

## The KP is the reference; QEMU follows it where we test

A test is trusted for QEMU-only runs once it gives the same result on the KP and in QEMU. A bug or a difference found
here is handled in this order:

1. Make it show in QEMU. If QEMU hides it, fix the emulator first (or, when it does not matter for what we test, list
   it below as a known difference).
2. Fix the mod or the tool, with a QEMU test that fails before the fix and passes after it.
3. Run the KP case again.

The QEMU side of the mods group is `tests/test_qemu_mods_live.py` (every mod on and off live, all on through live view
and a shot) and `tests/test_qemu_mods_each.py` (every mod alone at boot: patches read back, mode 1, live view, a shot,
MENU); `tests/test_qemu_mods.py` runs them all together.

### QEMU and the KP: known differences

- [ ] After movie standby QEMU's Pool 0 reaches down over the KPHB slots and LV after movie overwrites the modules; the KP keeps them (`docs/stage4-stage6.md`)
- [x] Viewfinder metering: QEMU meters from `/machine scene-ev`, and the status screen shows Tv/Av (`tests/test_qemu_ae.py`, `docs/qemu-plan.md` Q8)
- [ ] QEMU runs on DC IN: no battery levels, no battery sag under load
- [ ] Movie recording is modelled since 2026-12-23 (`docs/movie-qemu-plan.md`), but progressive only and with an encoder that never runs late, so whether the KP keeps up with a higher bitrate is checked on the KP only. Face detection reports the faces it is given (`tests/test_qemu_face.py`), it does not find them in the picture. `tests/test_qemu_mods_behaviour.py` covers `usb_normal` (cable plug, kp-keys `usb`, with AUTO_TEST_MODE forced) and `eye_af_side` (a face put into the AF data with gdb)
