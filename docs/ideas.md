# Ideas for new features (2026-12-23)

For the owner to choose from; nothing here is started unless it says so. Each idea rests on something that already works; the last
column is the first step, always in QEMU. Size: S = hours, M = days, L = a week or more. Sony-style features and what blocks
them are in [features.md](features.md); native-menu ideas in [native-menu.md](native-menu.md).

## Best value for the work

| # | Feature | What it gives | Built on | Size | Risk / open question | First step |
|---|---|---|---|---|---|---|
| 1 | **Pre-record** in the MJPEG app (built 2026-12-23: `prerec_s`, and `prerec_go` to go on recording after RAW): it records all the time into RAM, RAW saves the last N seconds | the moment before you pressed: birds, sport, lightning | the RAM burst and its writer task (`burst_s`); every preset is about 7..11 MB/s, so 10 s is about 110 MB | S-M | memory shared with stills: keep `POOL_MARGIN`; the codec runs all the time, so battery and heat | let the burst block wrap and write it from its oldest frame |
| 2 | **Trigger on movement** for stills (`motion.kphb`) or a clip (`motion=` in MJPEG.INI, with pre-record), both built 2026-12-23 | camera traps, lightning, a slow-motion clip that starts by itself | the live-view luma that `lvtrack` and `lvhist` read; MJPEG clip start; the Fine Focus and Stack way to shoot | S-M | exposure steps look like movement: compare blocks after removing the mean | block differences on a 45x30 grid, 10 times a second |
| 3 | **Time-lapse with ramping** (day to night; Studio job built 2026-12-23: "Follow the light" in the Intervalometer card, `docs/kp-studio-api.md` "Ramping"; in the camera: `timelaps.kphb`, `docs/apps.md`) | no jumps in brightness at sunset | the live-view exposure the agent already sends to Studio; `setting_set`; Studio's interval job | M | the viewfinder meter in M is enough (no live view); wear: one shutter action per frame | the KP checks in the handoff |
| 4 | **Settings per lens** (built 2026-12-23: the USER Mode BOX list opens on the box of the lens that is on; OK loads it) | AF fine adjustment, crop, SR focal length and Fx keys follow the lens | `userbox`, lens ROM id from `CameraInformationService` | S | must not change settings behind the owner's back: ask on the screen first | show the lens id in Camera info |
| 5 | **Several background apps at once, started at boot** (built 2026-12-23: three, `uses=` and `auto=1` in APPS.INI) | histogram box, Fx While Pressed and MJPEG together, without a visit to the menu | the menu's `bg=1` start; now one overlay at a time | M | open: two apps on one OSD layer, now refused | two apps on their own halves of one layer |
| 6 | **ND filter without a filter** (built 2026-12-23: Live ND, `livend.kphb`, `docs/apps.md`; from normal DNG shots: Star Trails in average mode): averages live-view frames into one picture, or keeps the brightest value | smooth water in daylight, less noise, no shutter wear | the 3000x2000 frames of the MJPEG 3K preset, 16-bit sums | M | 17 to 20 million instructions per frame, 25 to 32 ms with the camera's own tasks in QEMU; the KP's memory speed decides whether it keeps up with 15 frames/s | the KP checks in `docs/handoff.md` |

## More to try later
- **Sound in MJPEG clips**: built 2026-12-23 (`sound=` in MJPEG.INI, on by default; `docs/mjpeg-video.md` "Sound").
- **Waveform and false colour** on the camera, as Studio has them: waveform built 2026-12-23 (`lvhist.kphb`); false colour needs per-pixel work
  on the display layer, so only for a frozen frame. M.
- **Blend the shots in the camera**: built 2026-12-23 in `startrail.kphb`: HDR / low noise (hand-held too) and focus stack. Open: panorama
  from the same alignment (the picture gets larger than one frame, so a new DNG header). M.
- **Focus map after a stack**: built 2026-12-23: Focus stack shows which shot each part came from, and grey where none has detail.
- **Star trails and lighten blend in the camera** from a series of DNGs: built 2026-12-23 (`startrail.kphb`). Hot pixels go out
  without a dark frame (five shots or more). The preview and thumbnail in the DNG show the result. Open: closing the gaps between shots. S.
- **Star stack** (round stars and less noise without a tracker): built 2026-12-23 in `startrail.kphb` (`kphb_stars.h`). Open, by use:
  a sharp ground in the same file (sky and ground told apart by which way the shots agree better; a plain sky with a gradient agrees
  either way, and a wrong guess there smears faint stars, so for now *Average* gives the ground), M; cubic interpolation per colour
  (stars as small as in one shot instead of about a tenth wider, for an estimated 0.5 billion instructions a shot on top of 2.5), S.
- **Hyperfocal and depth-of-field box** from the lens position, focal length and aperture. S, but the distance table of a lens is
  only as good as its ROM.
- **Studio: record MJPEG over USB** straight to the computer, with no card limit: the feed already carries JPEGs. M.
- **Studio: replay a QEMU or KP session** (keys, dials, log) from one file, for bug reports. M.

## Processor: where there is still something to gain
- **No divide instruction.** The Cortex-A9 divides in software (dozens of instructions). Grad ND and Astro Process divided for every
  pixel; taking it out made them 22 and 4 times shorter (QEMU, instruction count). Rule for new apps: no `udiv`/`sdiv` or `/ variable`
  in a pixel loop. The other apps divide once per frame, which costs nothing. `-O2` instead of `-Os` changed nothing.
- **NEON** (8 or 16 pixels per instruction) would help 6, false colour and frame averaging the most. Not known: whether this chip
  has it. The Doom build proves the scalar VFP on the KP. To find out: read MVFR0 and MVFR1 in an app that has VFP switched on
  (a read only), then write one loop both ways. Apps started in the script task have VFP off.
- **Let hardware do it**: JPEG codec, scaler (ColorProcess) and the AE cell sums exist already for every live-view frame. An app that
  needs brightness per region should read the AE cells instead of the picture.
- **Do not poll**: in live view DC core is about 84 % idle in QEMU, so the apps are not short of time but of latency. A loop above the
  LV task must sleep on the VSYNC flag (`docs/mjpeg-video.md`, "Steady timing").
