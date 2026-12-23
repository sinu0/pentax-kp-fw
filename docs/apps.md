# The apps on the card: what they do, keys, files

For the person with the camera. The apps run in RAM; switching the camera off removes them. How the launcher and the card work inside: [launcher-menu-plan](launcher-menu-plan.md).

**Open the launcher:** hold GREEN + INFO. **Tabs and lists:** INFO goes to the next tab, UP/DOWN choose, LEFT/RIGHT jump to the next group (Video, Shooting, Darkroom, Stars, Other), OK starts. The list opens where it was left. To change order or groups edit `KPHB\APPS.INI` (`group=`). A *background* app keeps running after the launcher closes and has an ON mark; OK on it again stops it. Up to three run together when they do not need the same thing (the live view box or the RAW key). `auto=1` under an app in `KPHB\APPS.INI` starts it with the camera; hold GREEN at power-on to leave that out.

Most of this has only run in the emulator. What was checked on a real KP, and what still has to be, is in [handoff](handoff.md).

## Video

**MJPEG Video** (background): AVI clips at sizes and rates that the camera's own movie mode does not have.
- GREEN: list of presets and quality. RAW: start and stop. After a new preset leave live view and enter it again.
- Presets: 2000x1120 at 24, 2000x1328 (3:2) at 30, 2560x1088 at 30, 2992x1680 at 15 or 24, 2992x2000 at 22, 1920x1088 at 50, 1920x800 at 60, slow motion 1280x720 at 100, 960x544 at 150, 848x480 and 640x368 at 200 frames/s.
- Sound: 48 kHz stereo from the camera's microphone, except in slow motion.
- INFO in the list: pre-record of 3, 5 or 10 s (RAW then writes the seconds *before* the press), *5 s + ON* (the same, but the clip goes on until the next RAW), or a clip whenever something moves.
- Clips: `KPHB\MJPEG\MJP_nnnn.AVI`. Settings: `KPHB\MJPEG.INI`, every key is in the head of `mods/assets/kphb/mjpeg.c`.

**Live ND** (background): one long exposure from live-view frames, 2992x2000, without a filter and without moving the shutter. Tripod, focus first, start the app, then enter live view.
- RAW: start; RAW again: stop and save. A half press, leaving live view, the power switch and stopping the app also end it and save.
- GREEN: *Average* (smooth water, people who walk through fade away, less noise) or *Lighten* (light trails, light painting).
- The box on the screen counts the frames taken and skipped. Average may run as long as you like: after 256 frames (17 s) it takes every second frame, then every fourth, so all of the time counts the same.
- The exposure of each frame is the one of live view; what is burnt out there stays burnt out.
- Pictures: `KPHB\LIVEND\LND_nnnn.JPG`. `KPHB\LIVEND.INI`: `lighten=1` to start with Lighten, `frames=2..256` to end by itself, `tiff=1` for a 16-bit TIFF beside the JPEG of an average (36 MB).

## From the shots on the card

These take DNG shots from the newest DCIM folder and only read them. The new DNGs open in any raw converter.

| App | What it does | Keys | Result |
|---|---|---|---|
| Trails ND HDR Focus | The last N shots in one: *lighten* (star trails), *comet* (the same, but the trails fade towards their start) or *average* (like an ND filter). *HDR / low noise*: 2 to 8 shots, the best one first, become one 16-bit DNG. A bracket gives the highlights of the darkest shot and the shadows of the brightest; a burst of equal shots gives less noise. Hand-held works: the shots are lined up, and where something moved the first shot counts. *Focus stack*: the frames of Fine Focus and Stack (or of any focus series) become one picture that is sharp all over (right after a series the app opens ready for it, just press OK); around near edges in front of a far background a soft seam can show. A map then shows which shot each part came from; grey where the scene does have detail means a focus step is missing there. *Star stack*: a night sky from a fixed tripod, averaged with the sky held still, so the stars stay round without a tracker (below). The first three take hot pixels out from 5 shots on, Star stack always | LEFT/RIGHT 1, UP/DOWN 10 shots, INFO way, OK start, hold MENU to stop | `KPHB\TRAILS\TRnnnn.DNG` |
| Grad ND | The last two shots, one for the sky and one for the ground, joined along a tilted horizon | UP/DOWN line, LEFT/RIGHT value, OK start | `KPHB\GRADND\OUT.DNG` (written over each time) |
| Astro Process | Astro look for the last shot: darker sky, clarity, stars, colour cast, fringes, corners | UP/DOWN line, LEFT/RIGHT 0..5, OK start | `KPHB\ASTRO\ASnnnn.JPG`, half size |

**Star stack** (INFO in Trails ND HDR Focus until it says so):

- Shoot 5 to 30 DNGs with the same settings, one right after the other, each short enough for round stars. The first one must show clear stars: the others are lined up with it, and the header comes from it. If it does not, LEFT leaves it out.
- The noise falls with the square root of the number of shots (10 shots: a third). A shot whose stars do not fit the first one (clouds, a knocked tripod) is left out and counted on the screen. With fewer than 10 stars in the first shot, or no second shot that fits, nothing is written.
- The ground blurs, because the sky turns above it. Run *Average* on the same shots too: there the ground is sharp and as clean, and the two DNGs can be joined at the horizon in an editor. Crop the outer edge: fewer shots reach it.
- Stars get wider than in one shot: 14 % for a sharp one of 2.2 pixels, 5 % for one drawn out by 15 s at 20 mm, because shots move by whole colour cells (2 pixels).
- Wide lenses: the corners move differently from the middle, and the app follows that. Error in the worst corner, calculated for a lens with up to 3 % distortion: 10 shots of 20 s at 16 mm 0.9 pixels, at 10 mm 1.6; 10 minutes at 16 mm 3.6, at 50 mm 2.5. So keep a series under about 5 minutes with a wide lens. (Shift, turn and scale alone would leave 39 pixels at 16 mm after 200 s.)
- Limits: up to 255 shots; the sky may move up to 512 pixels more or less than expected from one shot to the next, so no long pauses, above all with a long lens.

## Time-lapse from day to night

**Time-lapse** (background): a picture every few seconds, and the exposure follows the light, without a computer. The same rule as "Follow the light" in KP Studio.
- Set up: tripod, mode dial on **M**, lens on A, focus on **MF**, drive mode Single, Sensitivity Steps (Custom 1 menu) on *As EV Steps*, the first exposure as you like it. Stay on the status screen, not in live view. Cover the eyepiece: the camera meters through the viewfinder.
- RAW: start and stop. During an exposure the camera does not see its keys: press between pictures, or hold RAW until the exposure ends. The box on the status screen has the number of pictures, the change of the light since the first one and the seconds to the next. The camera turns the screen off a few seconds after each picture; a half press shows it again. If something is not set up right it says what, and takes no picture. If a series ends before its time, the reason stays in the box until the next RAW.
- The first picture sets how bright they all are. After each picture the exposure changes by one EV step at most: when it gets dark the shutter first, up to the longest you allow, then ISO; when it gets light the other way round. The aperture stays.
- At the end the exposure stays where the light took it. The camera does not switch itself off during a series; your Auto Power Off setting is not changed and works again after it.
- If RAW (Fx1) also switches the file format on your camera, the start press does that too: give Fx1 another function first, or none.
- Settings, all optional: `KPHB\TIMELAPS.INI` with `every_s` (5..3600, normally 10), `frames` (1..9999, normally 300), `shutter_max_ms` (17 = 1/60 s, 500 = 0.5 s, 30000 = 30 s; at least 4 s shorter than `every_s`; without it, as long as `every_s` allows) and `iso_max` (normally 3200; 100 = change only the shutter).

## Live view helpers (background)

| App | What it does | RAW key |
|---|---|---|
| Fine Focus and Stack | Moves the focus in small steps, takes a focus stack. AF lever on AF | Opens the focus keys (the box on the screen lists them); again: starts the stack |
| Motion Shot | A picture whenever something moves. Tripod, focus first | Arms and disarms |
| LV waveform | Brightness (bottom to top) for every place left to right in the picture, so it shows *where* it is too bright; red at the top = burnt out. The camera has its own histogram | |
| Tone Curve | The tone curve in use | |
| Star FWHM | Size of the brightest star in the middle: smaller is sharper | |
| Star AF | The same, and focuses on that star | Starts the focus sweep |
| AstroTracer T3 | Measures how fast a star drifts and works out the longest exposure; it does not move the sensor | Starts the 3 s measurement |
| LV Tracker | A box that follows what was in the middle | Locks on the middle |

Settings, all optional: `KPHB\FOCSTACK.INI` (`shots`, `step`, `reverse`, `delay_ms`, `return_zero`), `KPHB\MOTION.INI` (`sens` 1..9, `cells`, `shots`, `gap_ms`, `dry=1` to try without pictures).

## Other

| App | What it does |
|---|---|
| Fx While Pressed (background) | One setting changes while a button is held. `KPHB\FXHOLD.INI`: `key=raw`, `green`, `afmode`, `erase` or `light`; `preset=spot_meter`, `raw_plus`, `hdr`, `zebra` or `mono` |
| AF Point H/V (background) | Remembers the AF point for each way the camera is held |
| USER Mode BOX | Eight sets of camera settings on the card. UP/DOWN choose, RIGHT save, OK load (an empty one: save). A box remembers the lens it was saved with: with that lens on, the list opens on its box, so OK is enough |
| USB connect | Starts the USB connection by hand |
| Doom | Arrows move, AF or shutter fire, ERASE back |
| Firmware log, State snapshot (background) | For bug reports: `KPHB\FW.LOG`, `KPHB\SNAP.TXT` (RAW adds one) |

If an app does not start or the camera hangs: take the battery out. After a hang during start the next start is in safe mode, without the mods and without apps that start by themselves (only when the card has a `KPHB\MODS.INI`; without one, hold GREEN at power-on).
