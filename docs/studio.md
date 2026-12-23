# Prism Studio: user guide

Tethered shooting for the Pentax KP in a browser: live view with exposure and focus aids, camera control, automations, and a library with ratings and export. This page is for the person with the camera. The HTTP and WebSocket interface is in [kp-studio-api](kp-studio-api.md).

Not everything here has been tried on a real KP; what still has to be checked there is in [handoff](handoff.md). The pictures come from the emulated camera, over a drawn landscape.

## Start

```sh
./kp studio --demo        # no camera: made-up pictures, to look around
./kp studio --emu         # the emulated camera (boots it too)
./kp studio               # the real KP over USB; the card must be the launcher card, its agent answers Studio
```

Open http://127.0.0.1:8732/. Building it needs Rust (`cargo`).

| Option | What it does |
|---|---|
| `--allow-shoot` | Studio may release the shutter of the real KP. Without it Studio refuses; the emulator and the demo do not need it |
| `--port N` | another port on 127.0.0.1 |
| `--sessions-dir DIR` | where the pictures go (normally `ext/studio-session/`) |
| `--listen 0.0.0.0:8732 --client-pin PIN` | opens the client viewer to the local network; the PIN has 6 characters or more. Other computers reach the viewer only, never the camera controls |
| `--v4l2 /dev/videoN` | live view as a webcam for OBS or a video call (needs a v4l2loopback device); `--v4l2-osd` also puts the camera's display on it |

Developing RAW files on the computer needs `dcraw_emu` (LibRaw) and ImageMagick; the `{lens}` name in file names needs `exiftool`, else the focal length is used.

## Capture

![Capture: live view with focus peaking, thirds and level; histogram, aids and waveform on the right](img/manual/studio-assist.jpg)

The live view in the middle, tools on the left, camera and focus on the right, the filmstrip below. Press **?** for all the keys. A small arrow (or a right click) on a tool opens its options.

**What the picture shows (layers):** HUD (`1`, clean picture with Studio's own values and level), LV OSD (`2`, the camera's own display on top), Clean (`3`), OSD (`4`, the display alone). *LV JPG* (`6`) lets the camera compress the live view, which is much faster over USB; *LV ½* (`5`) halves its size.

| Aid | Key | What it is for |
|---|---|---|
| Peak | P | focus peaking; colour and sensitivity in its options |
| Zebra | Z | overexposed areas |
| IRE | F | false colour |
| Wave, Parade, Vector | W, R, V | waveform, RGB parade, vectorscope with a skin line |
| Map | M | sharpness in a 6 x 4 grid: tilt, field curvature |
| Spot | U | spot meter; two spots show the difference in EV |
| Level | E | roll and pitch from the camera's own sensor |
| Astro | I | size of the stars (HFR, FWHM) and its trend: focus for the smallest value |
| Even | J | evenness of a backdrop in EV, also on a photo in Library |
| Grid | G | framing guides and aspect masks |
| Look | K | mono, warm, filmic or your own `.cube` LUT; the camera's files do not change |
| Layout | D | an art director's PNG, SVG or JPG over the picture |
| Onion, A\|B | O, B | a reference picture over the live view, or beside it with a divider |
| Flip, Loupe | H, L | mirror; 2x and 4x |
| Trap | T | fires the shutter when something moves or lightning flashes in the region you drew. It is always disarmed at the start, and has a pause between shots and a limit of shots |
| Live avg | N | preview of a long exposure (mean or Lighten of the last frames). Only a preview, nothing is shot |
| SKU | Q | reads a barcode or QR code (a USB scanner, or the live view in Chromium) and files the next pictures under it |

![Capture with the exposure and camera cards; the last shots below](img/manual/studio-capture.jpg)

**Shooting:** `S` is the shutter, `A` autofocus (half press); a self-timer of 2, 5 or 10 s is beside the shutter. `,` and `.` move the focus by 25 steps, `[` and `]` by 100. The focus card marks two positions A and B and moves between them. The focus motor turns only in live view, and very small steps do nothing on some lenses.

**Camera card:** shutter, aperture, ISO, white balance and Kelvin, exposure compensation, file format, metering, AF mode, drive. Presets keep a set under a name, Undo goes back. Metering, AF mode and drive work from the status screen only; the camera's control panel blinks once when they are set.

**Sound cues** (in the side bar) beep for a shot, an error, a temperature warning and a finished job. The thermometer in the top bar shows the camera's own sensors.

## Automations

![Automations: focus stacking, focus pull, intervalometer and HDR bracketing](img/manual/studio-automations.jpg)

One job runs at a time; Cancel lets go of every key it holds.

- **Focus stacking:** N frames with a focus step between them. *Find range* drives through the scene, measures the sharpness and proposes start, step and number.
- **Focus pull:** from A to B in a set time, with easing, for video.
- **Intervalometer:** a picture every N seconds, also Bulb. *Follow the light* changes the shutter, then ISO, from day to night and back (mode M, MF, status screen; cover the eyepiece). The exposure stays where it ended.
- **HDR bracketing:** 3 to 9 frames around the present exposure compensation, which is put back after.
- **Export** (below).

The camera can do focus stacks, time-lapses and motion shots without a computer too: [apps](apps.md).

A footswitch or a script can release the shutter with `curl -X POST http://127.0.0.1:8732/api/trigger`.

## Library

![Library: one shot large, with its data, histogram and rating](img/manual/studio-library.jpg)

Browse the card, compare, rate, download. The folder *MJPEG* has the clips of the MJPEG Video app and plays them.

- **Tether:** new pictures, from Studio or from the camera's own button, are found and downloaded by themselves.
- **Keys:** arrows change the picture, `1`-`5` stars, `0` none, `6`-`9` and `-` colours, `P` pick, `X` reject, `S` side by side, `F` focus mask, `E` clipping, `C` colour pins, Space 1:1.
- **RAW** develops the DNG or PEF on the computer; the look panel can take the white balance from a grey card.
- **Ratings and notes** go into `.json` and `.xmp` files beside the picture, which Lightroom, Capture One and darktable read. A RAW and its JPEG count as one picture.

**Sessions** keep a job together: `Captures/<Look>/`, `Selects/`, `Output/`, `Trash/`. The name of the next files is a template of `{session}` `{sub}` (the Look) `{date}` `{seq}` `{seq:04}` `{orig}` `{iso}` `{lens}`. *Backup to* copies every download to a second folder. Nothing on the card is changed or overwritten.

**Export** (Automations): *Collect Selects* links or copies the picks with their ratings, *Export proofs* makes JPEGs with a caption and a watermark, *Contact sheet* makes a printable page.

**Client viewer:** the button in the top bar opens the pictures in a second window, or shows a QR code for a tablet on the same network. A client can rate and comment, and sees only what this session has downloaded.

## Tools

![KP Body: the camera's back with its live screen; the launcher is open on it](img/manual/studio-body.jpg)

- **KP Body:** the camera's back with its live screen. Press the buttons and turn the dials with the mouse. *KPHB launcher* presses GREEN and INFO together.
- **Developer:** the camera's log, a shell with a list of refused commands, the files on the card, the runtime mods (on and off at once, [mods](mods.md)), sync of the app files, and *Reset UI*.
- **Emulator scene** (only with `--emu`): brightness of the scene, roll, temperature, distance of the subject from focus.

## If something does not work

| What you see | Try |
|---|---|
| `Connecting…` stays | the camera must have started from the launcher card; `./kp usb info` tests the same link. On Linux a file manager may have taken the camera: `gio mount -l` lists it, `gio mount -u` lets it go |
| The camera shows `PC DEBUG` | plug the cable in after the camera has started, not before (reported by a user, [issue 2](https://github.com/sinu0/pentax-kp-fw/issues/2)) |
| Studio does not shoot | on the real KP start it with `--allow-shoot` |
| A shot in live view gives no file | the camera waits for focus: `AF did not lock`. Use MF, or a subject with contrast |
| Focus steps do nothing | go to live view, AF lever on AF, larger steps |
| The camera hangs | take the battery out; nothing was written to its firmware |
