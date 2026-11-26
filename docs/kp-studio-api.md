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
| `POST /api/dial` | `{"dial": "fd", "val": 1}` | `{"ok": true}`: `fd`/`rd` +-N, `md`/`sfd` position (the agent knows only these four; the 3rd e-dial's key ID is not decoded yet) |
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
{"connected": true, "demo": false, "usb": "25fb:017f", "fps": 31.5, "frame_ms": 21,
 "gui_mode": 1, "gui_mode_name": "StatusScreen", "uptime_ms": 81548,
 "sd_total": 67860000000, "sd_free": 66790000000, "battery": null, "board": 15, "log_seq": 133, "error": null}
```
Fields the server cannot fill are `null` (`battery` is `null` until its source is decoded). `error` says why there is no camera (for example the `gio mount -u gphoto2://...` line when gvfs holds it) or why the agent does not answer; `null` when all is well.

## WebSocket `/ws/feed` (binary, server -> client)

Each message is one `KFRM` frame exactly as `KPHB_FRAME` (0x9F0A, `docs/kp-studio-plan.md` section 4) returns it: the 48-byte little-endian header, then LV NV12, OSD0, OSD1, with no padding after the last body (the server strips any PTP padding; the client refuses trailing bytes). The server does not re-encode and drops stale frames rather than queue them.

- When the server has a cached OSD (hash match, `osd*_len == 0`), the client keeps the OSD it last received.
- RLE OSD bodies (`flags_out` bit 3/4) are decoded by the client.

Client -> server text messages: `{"flags": 15}` sets the `KPHB_FRAME` P1 flags (default 15 = LV + OSD0 + OSD1 + RLE); `{"pause": true}` stops polling, `{"pause": false}` resumes it.

## WebSocket `/ws/events` (JSON text, server -> client)

- `{"type": "state", ...State}` once a second and on change
- `{"type": "log", "seq": 140, "text": "..."}` from `KPHB_LOG` (0x9F09)
- `{"type": "file", "path": "C:\\DCIM\\100_PENT\\IMGP0412.JPG", "size": 8123456}` when a new file appears after a shot (Stage 4)

## `--demo`

The server answers every call without a camera: frames from `ext/kp_live_*.png` (converted once to NV12 + OSD at start), a simulated focus position and dials, `State.demo = true`.
