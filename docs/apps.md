# The apps on the card: what they do, keys, files

For the person with the camera. The apps run in RAM; switching the camera off removes them. How the launcher and the card work inside: [launcher-menu-plan](launcher-menu-plan.md).

| I want to | App |
|---|---|
| film in 3K, in slow motion, or the seconds before the press | [MJPEG Video](#mjpeg-video) |
| blur water or people without a filter | [Live ND](#live-nd), or *Average* in [Trails ND HDR Focus](#trails-nd-hdr-focus) |
| see where the picture is burnt out | [LV waveform](#live-view-helpers) |
| focus finely, or stack a macro | [Fine Focus and Stack](#fine-focus-and-stack), then [Trails ND HDR Focus](#trails-nd-hdr-focus) |
| photograph what passes by when I am not there | [Motion Shot](#motion-shot) |
| film a sunset as a time-lapse | [Time-lapse](#time-lapse-from-day-to-night) |
| photograph stars | [Star FWHM, Star AF, AstroTracer T3](#stars), then *Star stack* or *Lighten* in [Trails ND HDR Focus](#trails-nd-hdr-focus) |
| keep sets of settings, for each lens too | [USER Mode BOX](#other) |
| change how the camera itself behaves | [Mods](#mods) |

## The launcher

| Apps | Mods |
|---|---|
| ![The Apps tab: a list in groups, with what the chosen app does below it](img/manual/launcher-apps.png) | ![The Mods tab: Zebra high is on](img/manual/launcher-mods.png) |

**Open the launcher:** hold the AF mode button, then INFO too. GREEN + INFO also works, but in M GREEN first sets the camera's exposure. MENU closes it.

| Key | In the launcher | With an app, in live view |
|---|---|---|
| OK | starts or stops the app and goes back to the camera | |
| RAW | | the app's action: start, stop |
| AF mode button | the settings of the app | the same (MJPEG Video: its list) |
| LEFT/RIGHT | next group (Video, Shooting, Darkroom, Stars, Other) | |
| INFO | next tab | |

**The apps show the same box**, at the bottom left: white = waits for a key, green = works, red = takes a picture or records. The last line says which key comes next. Time-lapse has it on the status screen; LV waveform and Tone Curve draw only their graph.

**Settings:** LEFT/RIGHT change, OK saves, MENU leaves all as it was. They are kept on the card, in the `.INI` files named below; those files take finer values too.

| Motion Shot | Time-lapse |
|---|---|
| ![The settings of Motion Shot](img/manual/settings-motion.png) | ![The settings of Time-lapse](img/manual/settings-timelapse.png) |

An app that runs has an ON mark. Up to three run together when they do not need the same thing (the live view box or the RAW key). To change order or groups edit `KPHB\APPS.INI` ([card](card.md), which also lists every other file). `auto=1` under an app in `KPHB\APPS.INI` starts it with the camera; hold GREEN at power-on to leave that out.

| Tab | What is on it |
|---|---|
| Apps | the apps below |
| Mods | changes to the camera's own behaviour, on and off at once ("Mods" below) |
| Info | board version, time since start, mods and apps that run, and the keys held now (a key tester) |
| Crash | the last fault that was caught (`KPHB\CRASH.TXT`); OK deletes it. After a fault the launcher opens here |
| Scripts | your `C:\script\*.TTL` files; what they may do: [launcher-menu-plan](launcher-menu-plan.md), "Scripts tab" |

**A first try:** AF mode + INFO, down to *LV waveform*, OK, then live view: the box at the bottom left shows the brightness of the picture. To stop it open the launcher, which is still on that line, and press OK.

Most of this has only run in the emulator. The pictures here come from it too, over a drawn landscape (`tools/manual_shots.py` takes them again). What was checked on a real KP, and what still has to be, is in [handoff](handoff.md).

## Video

### MJPEG Video

| AF mode button: the list | RAW: recording |
|---|---|
| ![List of presets with size and data rate](img/manual/mjpeg-list.png) | ![Red box with frames, rate and file name](img/manual/mjpeg-rec.png) |

A background app: AVI clips at sizes and rates that the camera's own movie mode does not have.
- AF mode button (or GREEN): list of presets and quality. RAW: start and stop. After a new preset leave live view and enter it again.
- Presets: 2000x1120 at 24, 2000x1328 (3:2) at 30, 2560x1088 at 30, 2992x1680 at 15 or 24, 2992x2000 at 22, 1920x1088 at 50, 1920x800 at 60, slow motion 1280x720 at 100, 960x544 at 150, 848x480 and 640x368 at 200 frames/s.
- Sound: 48 kHz stereo from the camera's microphone, except in slow motion.
- INFO in the list: pre-record of 3, 5 or 10 s (RAW then writes the seconds *before* the press), *5 s + ON* (the same, but the clip goes on until the next RAW), or a clip whenever something moves.
- Clips: `KPHB\MJPEG\MJP_nnnn.AVI`. Settings, all optional: `KPHB\MJPEG.INI`:

| Key | Values (normal) | |
|---|---|---|
| `preset` | 0..12 (0) | the list sets it; `bench` measures the speed of the encoder and the card |
| `quality_pct` | 50..150 (100) | size of a frame against the preset |
| `sound` | 0, 1 (1) | |
| `prerec_s` | 0..30 (0) | pre-record, seconds |
| `prerec_go` | 0, 1 (0) | 1 = the clip goes on after RAW |
| `motion` | 0..9 (0) | with `prerec_s`: a movement makes the clip; 9 sees the least change |
| `lv_cap` | 0, 1 (1) | 1 = the exposure is never longer than a frame, so dim light does not lower the frame rate, but the picture is noisier or darker |
| `burst_s` | 0..60 (3) | slow motion: seconds recorded into memory first; 0 = straight to the card |
| `slowmo_out_fps` | 0, 24, 30 (24) | playback rate of slow motion |
| `max_frames` | 0 = no limit (0) | ends the clip by itself |

  Keys for tests only (`override_sensor`, `ring_mb`, `3k_*`) are in the head of `mods/assets/kphb/mjpeg.c`.

### Live ND

![Live ND while it adds up frames: red box with frames, skipped frames and seconds](img/manual/live-nd.png)

A background app: one long exposure from live-view frames, 2992x2000, without a filter and without moving the shutter. Tripod, focus first, start the app, then enter live view.
- RAW: start; RAW again: stop and save. A half press, leaving live view, the power switch and stopping the app also end it and save.
- Settings: *Average* (smooth water, people who walk through fade away, less noise) or *Lighten* (light trails, light painting), when it ends, and a TIFF beside the JPEG.
- The box on the screen counts the frames taken and skipped. Average may run as long as you like: after 256 frames (17 s) it takes every second frame, then every fourth, so all of the time counts the same.
- The exposure of each frame is the one of live view; what is burnt out there stays burnt out.
- Pictures: `KPHB\LIVEND\LND_nnnn.JPG`. `KPHB\LIVEND.INI`: `lighten=1` to start with Lighten, `frames=2..256` to end by itself, `tiff=1` for a 16-bit TIFF beside the JPEG of an average (36 MB).

## From the shots on the card

These take DNG shots from the newest DCIM folder and only read them. The new DNGs open in any raw converter.

### Trails ND HDR Focus

![The last 30 shots, way: Lighten](img/manual/trails.png)

Several shots become one. LEFT/RIGHT change the number of shots by 1, UP/DOWN by 10, INFO goes to the next way, OK starts; hold MENU to stop. Result: `KPHB\TRAILS\TRnnnn.DNG`.

| Way | Shots | What you get |
|---|---|---|
| Lighten | night sky, tripod | star trails |
| Comet | the same | star trails that fade towards their start |
| Average | tripod | like an ND filter: water and people blur, less noise |
| HDR / low noise | 2 to 8, the best one first; hand-held works | one 16-bit DNG. A bracket gives the highlights of the darkest shot and the shadows of the brightest; a burst of equal shots gives less noise |
| Focus stack | the frames of Fine Focus and Stack, or of any focus series | one picture that is sharp all over |
| Star stack | night sky, tripod | round stars and less noise, without a tracker (below) |

- Lighten, Comet and Average take hot pixels out from 5 shots on, Star stack always.
- *HDR / low noise* lines the shots up; where something moved, the first shot counts.
- *Focus stack*: right after a series the app opens ready for it, just press OK. Around near edges in front of a far background a soft seam can show. A map then shows which shot each part came from; grey where the scene does have detail means a focus step is missing there.

**Star stack:**

- Shoot 5 to 30 DNGs with the same settings, one right after the other, each short enough for round stars. The first one must show clear stars: the others are lined up with it, and the header comes from it. If it does not, LEFT leaves it out.
- The noise falls with the square root of the number of shots (10 shots: a third). A shot whose stars do not fit the first one (clouds, a knocked tripod) is left out and counted on the screen. With fewer than 10 stars in the first shot, or no second shot that fits, nothing is written.
- The ground blurs, because the sky turns above it. Run *Average* on the same shots too: there the ground is sharp and as clean, and the two DNGs can be joined at the horizon in an editor. Crop the outer edge: fewer shots reach it.
- Stars get wider than in one shot: 14 % for a sharp one of 2.2 pixels, 5 % for one drawn out by 15 s at 20 mm, because shots move by whole colour cells (2 pixels).
- Wide lenses: the corners move differently from the middle, and the app follows that. Error in the worst corner, calculated for a lens with up to 3 % distortion: 10 shots of 20 s at 16 mm 0.9 pixels, at 10 mm 1.6; 10 minutes at 16 mm 3.6, at 50 mm 2.5. So keep a series under about 5 minutes with a wide lens. (Shift, turn and scale alone would leave 39 pixels at 16 mm after 200 s.)
- Limits: up to 255 shots; the sky may move up to 512 pixels more or less than expected from one shot to the next, so no long pauses, above all with a long lens.

### Grad ND

![Grad ND: horizon, transition, tilt and direction, with a preview of the mask](img/manual/grad-nd.png)

The last two shots, one for the sky and one for the ground, joined along a tilted horizon. UP/DOWN choose a line, LEFT/RIGHT change it, OK starts. Result: `KPHB\GRADND\OUT.DNG`, written over each time.

### Astro Process

![Astro Process: six levels from 0 to 5](img/manual/astro-process.png)

An astro look for the last shot: darker sky, clarity, stars, colour cast, fringes, corners. UP/DOWN choose a line, LEFT/RIGHT set 0 to 5, OK starts. Result: `KPHB\ASTRO\ASnnnn.JPG`, half size.

## Time-lapse from day to night

![The box on the status screen during a series: picture 1 of 300, change of the light, seconds to the next](img/manual/time-lapse.png)

A background app: a picture every few seconds, and the exposure follows the light, without a computer. The same rule as "Follow the light" in KP Studio.
- Set up: tripod, mode dial on **M**, lens on A, focus on **MF**, drive mode Single, Sensitivity Steps (Custom 1 menu) on *As EV Steps*, the first exposure as you like it. Stay on the status screen, not in live view. Cover the eyepiece: the camera meters through the viewfinder.
- RAW: start and stop. During an exposure the camera does not see its keys: press between pictures, or hold RAW until the exposure ends. The box on the status screen has the number of pictures, the change of the light since the first one and the seconds to the next. The camera turns the screen off a few seconds after each picture; a half press shows it again. If something is not set up right it says what, and takes no picture. If a series ends before its time, the reason stays in the box until the next RAW.
- The first picture sets how bright they all are. After each picture the exposure changes by one EV step at most: when it gets dark the shutter first, up to the longest you allow, then ISO; when it gets light the other way round. The aperture stays.
- At the end the exposure stays where the light took it. The camera does not switch itself off during a series; your Auto Power Off setting is not changed and works again after it.
- If RAW (Fx1) also switches the file format on your camera, the start press does that too: give Fx1 another function first, or none.
- Settings, all optional: `KPHB\TIMELAPS.INI` with `every_s` (5..3600, normally 10), `frames` (1..9999, normally 300), `shutter_max_ms` (17 = 1/60 s, 500 = 0.5 s, 30000 = 30 s; at least 4 s shorter than `every_s`; without it, as long as `every_s` allows) and `iso_max` (normally 3200; 100 = change only the shutter).

## Focus and movement

Background apps for live view.

### Fine Focus and Stack

![The focus keys in live view](img/manual/fine-focus.png)

Moves the focus in small steps and takes a focus stack. AF lever on AF, drive mode Single. The number of pictures and the step are in the settings.
- RAW opens the focus keys: LEFT/RIGHT one step, UP/DOWN size of the step, OK back to where the lens was, ERASE or MENU close.
- For a range: focus on one end, open the keys, move to the other end and press INFO. The stack then covers the way between the two.
- RAW again starts the stack; the last line of the box says how many shots and which step. RAW, the power switch or leaving live view stops it. Then merge it with *Focus stack* in [Trails ND HDR Focus](#trails-nd-hdr-focus).

### Motion Shot

![Motion Shot has just seen something move and takes picture 1 of 20](img/manual/motion-shot.png)

A picture whenever something moves. Tripod, focus first, drive mode Single. RAW arms it, with 3 s to step back; RAW again disarms.

It compares the mean brightness of small fields of the picture, so something about as bright as what is behind it is missed: raise the sensitivity.

### LV Tracker

![A box follows the balloon](img/manual/lv-tracker.png)

RAW locks on what is in the middle, and a box follows it; RAW again locks anew. It only shows the place, it does not move the focus.

### Settings files

What the settings write, with every value the files take; read when RAW is pressed:

| File | Key | Values (normal) | |
|---|---|---|---|
| `KPHB\FOCSTACK.INI` | `shots` | 2..99 (5) | a range set with INFO replaces it |
| | `step` | 0, 10..3000 (0) | 0 = worked out from the aperture; else about 1 µm of focus shift at the sensor each |
| | `reverse` | 0, 1 (0) | 1 = the other direction |
| | `delay_ms` | 100..10000 (500) | wait after each move of the lens |
| | `return_zero` | 0, 1 (1) | 0 = leave the lens at the last frame |
| `KPHB\MOTION.INI` | `sens` | 1..9 (5) | 9 sees the least change |
| | `cells` | 1..200 (4) | how many of the 24 x 16 cells must move; more ignores small things |
| | `shots` | 1..999 (20) | pictures, then it disarms itself |
| | `gap_ms` | 0..60000 (1000) | between a picture and the next look |
| | `dry` | 0, 1 (0) | 1 = count only, no pictures |

## Live view helpers

Background apps without keys; they only draw.

| LV waveform | Tone Curve |
|---|---|
| ![Waveform box at the bottom left](img/manual/lv-waveform.png) | ![Curve at the top right](img/manual/tone-curve.png) |
| Brightness (bottom to top) for every place left to right in the picture, so it shows *where* it is too bright; red at the top = burnt out. The camera has its own histogram | The tone curve in use |

## Stars

Background apps for live view, with a star in the middle.

| Star FWHM | Star AF | AstroTracer T3 |
|---|---|---|
| ![Size of the star, now and the best so far](img/manual/star-fwhm.png) | ![Focus sweep with its five steps](img/manual/star-af.png) | ![Drift of the star and the longest exposure](img/manual/astrotracer.png) |
| Size of the brightest star in the middle: smaller is sharper | The same, and RAW starts a focus sweep on that star | RAW measures for 3 s how fast a star drifts and works out the longest exposure; it does not move the sensor |

## Other

| App | What it does |
|---|---|
| Fx While Pressed (background) | One setting changes while a button is held; which ones is in its settings. `KPHB\FXHOLD.INI`: `key=raw`, `green`, `afmode`, `erase` or `light`; `preset=spot_meter`, `raw_plus`, `hdr`, `zebra` or `mono`. Without the file: RAW and spot metering. Any other setting: `setting_id=` (below 0x1AE) and `hold_val=` (0..255) instead of `preset` |
| AF Point H/V (background) | Remembers the AF point for each way the camera is held |
| USER Mode BOX | Eight sets of camera settings on the card. UP/DOWN choose, RIGHT save, OK load (an empty one: save). A box remembers the lens it was saved with: with that lens on, the list opens on its box, so OK is enough |
| USB connect | Starts the USB connection by hand |
| Hello | Colour test of the screen, back after 1.5 s |
| Doom | Arrows move, AF or shutter fire, ERASE back |
| Firmware log, State snapshot (background) | For bug reports: `KPHB\FW.LOG`, `KPHB\SNAP.TXT` (RAW adds one) |

![USER Mode BOX: two boxes are saved, the third is empty](img/manual/user-box.png)

## Mods

Small changes to the camera's own firmware, in RAM only: gone when the camera is off, unless you choose *Save for the next start*, which writes `KPHB\MODS.INI`. OK turns a mod on or off, LEFT/RIGHT change its value, *All off* puts everything back. Studio has the same list (Tools, Developer). `./kp card SD --mode launcher --mods` writes a first `MODS.INI` with the bitrate, 25-minute, zebra and movie AF mods on.

| In the menu | Key in `MODS.INI` | Values (offered first) | What it does |
|---|---|---|---|
| Bitrate % | `bitrate_factor_pct` | 100..200 (150) | higher movie bitrate; clips get shorter in proportion |
| No 25 min limit | `no_25min_limit` | 1 | clips may run on; the 4 GB limit stays |
| Zebra high | `zebra_high` | 200..255 (235) | Highlight Alert in live view blinks above this brightness. Turn Highlight Alert on in the camera's menu |
| Zebra low | `zebra_low` | 0..64 (16) | the same for shadows, below this brightness |
| Movie AF speed | `movie_af_speed` | 400..2500 (1250) | speed limit of the focus search in movies, pulses/s; stock 800 |
| Movie AF wobble % | `movie_af_wobble_pct` | 25..150 (75) | less focus breathing in movies, but a less certain direction in low contrast |
| LV AF speed | `lv_af_speed` | 5000..12000 (9000) | still live view, lenses driven by the body's motor; stock 7000 |
| Focus Limit pls | `focus_limit_pulses` | 500..16000 (3000) | live-view AF searches only this far |
| Eye AF (LV face) | `eye_af_side` | 1 right, 2 left | face detection focuses on this eye |
| AF.C Sensitivity | `afc_sensitivity` | 1 sticky .. 3 stock .. 5 snappy (5) | how soon AF.C follows a change |
| AstroTracer % | `astrotracer_speed_pct` | 25, 50, 75, 100 (50) | the sensor follows the sky at part of the speed, so ground and stars share the blur |
| Radiant -> KF | `custom_image_radiant` | `satobi`, `harubeni`, `katen`, `kyushu`, `fuyuno`, `gold` | the *Radiant* image tone gets this look |
| Muted -> Mono | `custom_image_mono` | `std`, `hard`, `soft`, `red`, `orange`, `yellow` | the *Muted* image tone becomes black and white, with a colour filter if you like |
| Crop 4:3 -> | `crop_43_mode` | `1.3x`, `1.7x` | changes the 4:3 crop; the KP's still menu has no 4:3, so it probably does nothing |
| USB as stock | `usb_normal` | 1 | USB as on a camera without debug mode; needs a restart |
| DebugMode label | `debug_banner` | `.`, `none`, or up to 11 letters | the *DebugMode* text on the status screen; needs a restart |

What takes effect at once and what was seen on a real KP: [mods](mods.md), "Live switching". `movie_progressive` (1080p50/60) hung the camera and is retired: a line of an old `MODS.INI` is ignored.

## Updating the card

- `./kp card SD --mode launcher` writes everything and makes `APPS.INI` anew; your `MODS.INI` stays.
- `./kp usb sync`, and *Sync KPHB files* in Studio, update over USB: the loader, launcher, agent, patcher and these apps: Hello, LV waveform, Doom, USB connect, MJPEG Video, Live ND, Fine Focus and Stack, Star AF, Firmware log, State snapshot, Motion Shot, Time-lapse, Trails ND HDR Focus. The others (Tone Curve, LV Tracker, Fx While Pressed, AF Point H/V, USER Mode BOX, Grad ND, Astro Process, Star FWHM, AstroTracer T3) and `APPS.INI` need the first way or `./kp usb put`.
- The loader, launcher, agent and patcher belong together: never copy only one of them.

## If something goes wrong

If an app does not start or the camera hangs: take the battery out. After a hang during start the next start is in safe mode, without the mods and without apps that start by themselves (only when the card has a `KPHB\MODS.INI`; without one, hold GREEN at power-on).

If the launcher does not open: was script mode turned on ([README](../README.md#on-a-real-pentax-kp), step 1; the camera switches itself off at its end), and is the firmware 1.31? Make the card again with the current version too: on a FAT32 card the KP does not find the long file names of versions from before 2026-12-23.

If the launcher lists only Hello and Doom, the card was made without `ext/dl/doom1.wad` by a version from before 2026-12-23, which lost the other entries: make it again with `./kp card SD --mode launcher`.
