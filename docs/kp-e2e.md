# End-to-end checks on the KP (`./kp e2e`)

Checks of the real Pentax KP that need the owner's hands or eyes, run at milestones: after a deploy (`smoke`), after
work on a part (its group), and before calling a stage done (all). `tools/kp_e2e.py` walks through the cases: each one
says what the owner does, waits for Enter, checks what a program can check and asks y/n for what only eyes can check.
Results go to `ext/e2e/<date>-<time>.md`; the camera log is kept by Studio in `ext/studio-session/<date>/camera.log`.

```
./kp studio --allow-shoot        # first, for every group but mods
./kp e2e --list
./kp e2e smoke                   # after every ./kp usb sync and restart
./kp e2e shoot feed launcher catcher
./kp e2e levers                  # only on the owner's request: lever switching wears the camera
./kp e2e mods                    # Studio stopped: one runtime mod at a time
./kp e2e mods:zebra_high         # one mod
```

| group | what | the owner |
|---|---|---|
| smoke | connected, agent up, exception catcher on, AGENT/MENU in RAM = card files, PATCHER.LOG clean, camera log on disk, exposure read-out | looks at the status screen |
| levers (only when named) | LV and movie through the agent (on the composition adjustment screen, mode 12, the tool presses OK), LV -> movie -> LV with the modules intact, the camera's own lever and MENU afterwards | uses the lever and MENU |
| feed | LV feed HW JPEG >= 30 FPS; HUD in LV, camera OSD outside | watches Studio |
| shoot | shot from the status screen, 3 from LV (MF), 1 from LV with AF | sets MF/AF |

The feed and shoot cases share one live view block (entered once, ended by the HUD case or the end of the run): each
entry works the mirror and the shutter.
| launcher | KPHB menu, its tabs, the Crash tab | opens and closes the menu |
| catcher | `crashtest`: blue screen, the camera runs on, `CRASH.TXT` | reads the LCD (last: it parks a test task) |
| mods | per mod of the menu's Mods tab: MODS.INI with only that mod, power cycle, every patch read back in RAM, then the effect: measured from a file the owner makes with the camera's own controls for `custom_image_mono` (JPEG saturation ~0), `crop_43_mode` (3520x2352), `movie_progressive` (field order progressive), `bitrate_factor_pct` (> 22 Mbit/s, stock top tier 21; the file is kept in `ext/e2e/mods/`), by eye for the rest; at the end the card's own MODS.INI back (a copy is kept in `ext/e2e/`) | power-cycles, checks the effect |

The mods group talks USB itself (`tools/kp_usb.py`), so Studio must be stopped. `usb_normal` runs last: it changes what
the camera offers on USB, and if this tool loses the link, the mod is turned off in the KPHB menu (GREEN+INFO, Mods).

## The KP is the reference; QEMU follows it where we test

A test is trusted for QEMU-only runs once it gives the same result on the KP and in QEMU. A bug or a difference found
here is handled in this order:

1. Make it show in QEMU. If QEMU hides it, fix the emulator first (or, when it does not matter for what we test, list
   it below as a known difference).
2. Fix the mod or the tool, with a QEMU test that fails before the fix and passes after it.
3. Run the KP case again.

The QEMU side of the mods group is `tests/test_qemu_mods_each.py` (every mod alone: patches read back, mode 1, live
view, a shot, MENU); `tests/test_qemu_mods.py` runs them all together.

### QEMU and the KP: known differences

- [ ] After movie standby QEMU's Pool 0 reaches down over the KPHB slots and LV after movie overwrites the modules; the KP keeps them (`docs/stage4-stage6.md`)
- [ ] No viewfinder metering in QEMU (AeSensorControl stub): Tv/Av stay empty on the status screen (`docs/qemu-plan.md` Q8)
- [ ] QEMU runs on DC IN: no battery levels, no battery sag under load
- [ ] Movie recording, AF motion, face detection and cable plugs are not modelled: the mods' effects there are checked on the KP only
