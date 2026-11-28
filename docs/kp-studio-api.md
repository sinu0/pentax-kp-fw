# KP Studio: server <-> web contract (v1)

The contract between `studio/server` (Rust, axum, `127.0.0.1:8732`) and `studio/web`. Both sides work against it; change it here first.

## HTTP

| Method, path | Body | Answer |
|---|---|---|
| `GET /` and `/<file>` | | static files from `studio/web/` |
| `GET /body.jpg` | | `emu/soc/kp_rear.jpg` (404 if missing) |
| `GET /api/state` | | `State` JSON (below) |
| `POST /api/cmd` | `{"lines": ["press menu", "sleep 300"]}` | `{"ok": true, "out": "..."}`: agent commands over `KPHB_CMD` (0x9F03/0x9F04) |
| `POST /api/key` | `{"key": "menu", "ms": 120}` | `{"ok": true}`: press = `hold`, wait `ms`, `release` |
| `POST /api/dial` | `{"dial": "fd", "val": 1}` | `{"ok": true}`: `fd`/`rd` +-N, `md`/`sfd` position (the agent knows only these four. The 3rd e-dial is switch id 0x2e, a count in switch-block byte 10 like fd/rd (table 0x40AA74E0), but the CC shell has no `SW_` command for it (only `SW_fd`, `SW_rd`, `SW_md`, `SW_sfd` near 0x400d4f74) and the DC's key-emulate name switch `FUN_4037486c` has no name for 0x2e, so the stock key emulation cannot turn it) |
| `POST /api/focus` | `{"steps": 200}` | `{"ok": true}`: `shell camctl_drivefocus <steps>` |
| `POST /api/af` | `{"on": true}` | `{"ok": true}`: `hold sws` / `release sws` |
| `POST /api/shoot` | `{}` | `{"ok": true}`: `hold sws`, `hold swr`, release both |
| `GET /api/ls?path=C:\DCIM` | | `{"ok": true, "entries": [{"name", "dir", "size"}]}` (0x9F05) |
| `GET /api/file?path=...` | | file bytes (0x9F07) |
| `GET /api/setting?id=0x2c3` | | `{"ok": true, "id": 707, "val": 0}` |
| `POST /api/setting` | `{"id": 707, "val": 1}` | `{"ok": true, "old": 0}`: ID < 0x2F8, val <= 0xFF, old value journaled |

Errors: HTTP 4xx/5xx with `{"ok": false, "error": "text"}`. Without a camera every call that needs it answers 503, except in `--demo`.

`State`:
```json
{"connected": true, "demo": false, "usb": "25fb:017f", "fps": 31.5, "frame_ms": 21, "lv": "720x480",
 "gui_mode": 1, "gui_mode_name": "StatusScreen", "uptime_ms": 81548,
 "sd_total": 67860000000, "sd_free": 66790000000, "battery": null, "board": 15, "log_seq": 133, "error": null}
```
Fields the server cannot fill are `null`. `lv` is the LV size the last frame carried, with ` half` when the agent halved it (`"360x240 half"`, `flags_out` bit 7); `null` while frames carry no LV. `battery` is the percent the camera's icon stands for (100, 66, 50, 33, 0), `"DC"` on the AC adapter, or `null` when the camera reports no level (`docs/usb-live.md`, "Exposure and battery"). `error` says why there is no camera (for example the `gio mount -u gphoto2://...` line when gvfs holds it) or why the agent does not answer; `null` when all is well.

## WebSocket `/ws/feed` (binary, server -> client)

Each message is one `KFRM` frame exactly as `KPHB_FRAME` (0x9F0A, `docs/kp-studio-plan.md` section 4) returns it: the 48-byte little-endian header, then LV NV12, OSD0, OSD1, with no padding after the last body (the server strips any PTP padding; the client refuses trailing bytes). The server does not re-encode and drops stale frames rather than queue them.

- When the server has a cached OSD (hash match, `osd*_len == 0`), the client keeps the OSD it last received.
- RLE OSD bodies (`flags_out` bit 3/4) are decoded by the client.
- `flags_out` bit 7: the LV is at half size (P1 bit 5 asked for it). The body is still NV12 of `lv_wh`; the client scales it to the OSD's size.

Client -> server text messages: `{"flags": 15}` sets the `KPHB_FRAME` P1 flags (default 15 = LV + OSD0 + OSD1 + RLE; add 0x20 for the LV at half size, so 47; other bits are dropped); `{"pause": true}` stops polling, `{"pause": false}` resumes it. Both are kept per connection: the camera is polled with the union of the flags of the unpaused clients, and only when all of them are paused does polling stop.

## WebSocket `/ws/events` (JSON text, server -> client)

- `{"type": "state", ...State}` once a second and on change
- `{"type": "log", "seq": 140, "text": "..."}` from `KPHB_LOG` (0x9F09)
- `{"type": "file", "path": "C:\\DCIM\\100_PENT\\IMGP0412.JPG", "size": 8123456}` when a new file appears after a shot (Stage 4)

## `--demo`

The server answers every call without a camera: frames from `ext/kp_live_*.png` (converted once to NV12 + OSD at start), a simulated focus position and dials, `State.demo = true`.

# v2 additions (Stages 3-6)

All v1 rules hold (errors, 503 without a camera, `--demo` answers everything). New fields may be `null` while their source is not decoded.

## Server options
- `--emu SOCKET`: talk to the agent in QEMU over the `kp-hostlink` unix socket (`./kp emu-link`) instead of USB. `State.usb` is then `"emu"`.
- `./kp studio --emu` starts `./kp emu-link` and the server together.

## Controls
| Method, path | Body | Answer |
|---|---|---|
| `POST /api/key` | `{"key": "menu", "action": "down"}` / `"up"` | `{"ok": true}`: hold/release for the KP Body tab (`ms` press stays as in v1); the server releases every key it holds when the last client disconnects |
| `GET /api/exposure` | | `{"ok": true, "mode": "Av", "shutter": "1/30", "aperture": "F2.8", "iso": "1600", "ev": "0.0", "battery": null}`, strings as the camera shows them (`"Bulb"`, `"AUTO 400"` with ISO AUTO, `"U1"`..`"U5"` for the user modes, battery as in `State`), `null` when unknown; refreshed with the 1 s status tick |
| `GET /api/screen.png` | | the LCD as PNG (LV under the active OSD0/OSD1, at the OSD size), from a frame polled for this request (up to 3 s, works with no tab open); 503 without a frame. Cheap way for scripts and agents to see the menus |

## Shooting
`POST /api/shoot` pauses frame polling from just before the shutter until the camera is back on a known GUI mode (or 5 s), then resumes; the answer comes after the shot: `{"ok": true, "file": "C:\\DCIM\\101_2611\\IMGP4425.DNG"}` or `"file": null` when no new file appeared (AF did not lock, card full, ...).

## Gallery & Tether
| Method, path | Answer |
|---|---|
| `GET /api/gallery?folder=C:\DCIM\101_2611` | `{"ok": true, "folders": [...], "files": [{"path", "name", "size", "local": "session/..." or null}]}` newest first; no `folder` = newest folder |
| `GET /api/exif?path=C:\DCIM\...\IMGP0001.PEF` | | `{"ok": true, "exif": {"shutter": "1/125", "aperture": "F2.8", "iso": 400, "focal_mm": 35, "focus_mode": "AF-S", "af_point": "auto", "af_defocus": 199}}` (the last three from the Pentax MakerNote: FocusMode, AFPointSelected, AFInfo byte 6) from the first 256 KB of a JPEG, DNG or PEF; fields the file lacks are left out, `{}` without Exif |
| `GET /api/thumb?path=...` | JPEG: the embedded preview of a DNG/PEF, or the JPEG itself scaled by the browser; cached on disk |
| `POST /api/download` `{"path": "..."}` | `{"ok": true, "local": "session/IMGP4425.DNG"}`; runs between frames, does not stop the feed for more than one chunk at a time |
| `GET /session/<name>` | a downloaded file |
| `POST /api/tether` `{"on": true, "auto_download": true}` | after each shot (Studio or the camera's own button) new files are found and downloaded; `{"type": "file", ...}` events as in v1, plus `"local"` |

Session folder: `ext/studio-session/<date>/` (outside git). Pick/reject/star go to `<file>.json` next to the file: `POST /api/rate {"local": "...", "rating": 0..5, "pick": true|false|null}`.

## Automation (jobs)
| Method, path | Body |
|---|---|
| `POST /api/jobs` | `{"type": "stack", "frames": 10, "step": 40, "settle_ms": 300, "return": true}` focus stacking (`camctl_drivefocus` steps between shots) |
| | `{"type": "pull", "from": 0, "to": 800, "duration_s": 5, "ease": "inout"}` focus pull A->B |
| | `{"type": "interval", "every_s": 10, "frames": 100, "bulb_s": null}` intervalometer (bulb = hold `swr` for that time, Bulb mode only) |
| `GET /api/jobs` | `{"ok": true, "jobs": [{"id", "type", "state": "running"|"done"|"failed"|"cancelled", "done", "total", "msg"}]}` |
| `DELETE /api/jobs/<id>` | cancel; the job releases every key it holds |

One job at a time (409 if one runs). Events: `{"type": "job", "id", "state", "done", "total", "msg"}`. HDR bracketing waits until the exposure-compensation setting ID is known.

## Dev
- `POST /api/cmd` stays the shell/agent entry (`shell X` is checked against the denylist).
- `POST /api/sync` `{}`: copies the built KPHB files to the card like `./kp usb sync` (read back each), answers the list of updated files.
- `/api/ls` and `/api/file` browse `C:\`, `A:\`, `E:\`.

## v2 clarifications (gaps found by the web client)
- `State` adds `"held"`: the keys the server holds down (`/api/key` `down`, `/api/af`), sorted, e.g. `["live"]`, sent as a state event at every change; `live`/`movie` are lever positions (held = LV/movie, `up` hands the lever back), only `swr` needs `--allow-shoot`.
- `State` adds `"focus_pos"` (the server's tracked focus position in `camctl_drivefocus` steps, 0 at server start, moved by `/api/focus`, AF resets nothing), `"tether": {"on": bool, "auto_download": bool}` and `"job"` (the running job object or `null`).
- Pull `from`/`to` are absolute `focus_pos` values; the server first moves to `from`.
- `POST /api/jobs` answers `{"ok": true, "id": 3}`. `job` events also carry the job's type as `"job_type"` (their own `"type"` is `"job"`). Easing: `"linear"`, `"in"`, `"out"`, `"inout"`.
- `POST /api/sync` answers `{"ok": true, "updated": [...], "same": [...]}`.
- `/api/key` key names are the agent's `keys[]` table in `mods/assets/kphb/agent.c` (e.g. `live`, `disp`, `menu`, `ok`, `info`, `green`, `sws`, `swr`); unknown names answer 400.
- `/api/gallery` files add `"rating"` and `"pick"` from the sidecar when the file is downloaded, else `null`.
- `/api/thumb` also serves PNG (as PNG), so the demo samples work.
