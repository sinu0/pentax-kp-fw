"""Live viewer: run a level-2 machine continuously and show its LCD in a local web page.

    kpemu.py soc view [--port 8765] [soc run options]      # then open http://127.0.0.1:8765/

The machine runs in a background thread in steps of STEP_MS guest time. The display device
writes each new LCD frame to `board["png"]` (a temporary file unless --png is given); after a
step the viewer picks it up. Key events from the page are queued and applied between steps.

    GET  /           the page (interactive Pentax KP rear body + inline JS/CSS)
    GET  /body.jpg   rear photo of the black Pentax KP, 905x695 (emu/soc/kp_rear.jpg; not in git: it is
                     Ricoh's product photo. Without it the hotspots sit on a plain grey body)
    GET  /frame.png  the latest LCD frame (overlaid into the body's LCD window)
    GET  /stream.mjpg  multipart/x-mixed-replace JPEG stream of the LCD, one part per changed frame (only when
                     the viewer has a `stream`, see emu/targets/qemu_view.py); the page shows it instead of polling /frame.png
    GET  /state      JSON: guest_ms, speed (wall s per guest s), frames, dial, sfd, log (last line), stop
    POST /key        JSON {"name": "menu", "down": true}; name is a BUTTONS label or a key name
    POST /dial       JSON {"dial": "Av"} or {"sfd": 1} or {"turn": "fd"|"rd"|"sd", "steps": 1}
    GET  /sources    JSON: current source spec, its error (or null) and the choices (framesource.list_sources:
                     cameras, files of `--set media_dir=DIR`, the test picture)
    POST /source     JSON {"spec": "/dev/video0" | file path | "logo:"}: live-view source from the next frame on
    POST /upload?name=clip.mp4   raw body saved into media_dir (a temporary one if unset); then POST /source it
"""
import json
import queue
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

from emu.soc import framesource, keys
from emu.soc.devices.cc_keys import DIAL_POSITIONS, parse_dial

BODY_IMAGE = Path(__file__).with_name("kp_rear.jpg")

STEP_MS = 20
MAX_UPLOAD = 500 << 20
MIN_HOLD_MS = 120          # > 2 CC 42 ms key-scan cycles so quick mouse clicks always register
MIN_HOLD_SHUTTER_MS = 350  # shutter full press needs ~300 ms for ReleaseCheckService
# label, key names pressed together, keyboard keys (KeyboardEvent.key; "Shift+Enter" for that chord)
BUTTONS = [
    ("MENU", ["menu"], ["m", "M"]),
    ("INFO", ["info"], ["i", "I"]),
    ("Up", ["up"], ["ArrowUp"]),
    ("Left", ["left"], ["ArrowLeft"]),
    ("OK", ["ok"], ["Enter"]),
    ("Right", ["right"], ["ArrowRight"]),
    ("Down", ["down"], ["ArrowDown"]),
    ("Playback", ["disp"], ["p", "P"]),
    ("Live view", ["live"], ["l", "L"]),
    ("Half press", ["sws"], [" "]),
    ("Release", ["sws", "swr"], ["s", "S", "Shift+Enter"]),
    ("Green", ["green"], ["g", "G"]),
    ("Erase", ["erase"], ["Backspace"]),
    ("AF/AE-L", ["afstart"], ["a", "A"]),
    ("RAW/Fx1", ["raw"], ["r", "R"]),
]
_BY_LABEL = {label: names for label, names, _ in BUTTONS}

# Hotspots mapped onto kp_rear.jpg (905x695, black Pentax KP), coordinates in % (left, top, width, height, shape, kind, target, title)
# kind: "key" (momentary), "toggle" (lever toggle), "dial" (mode dial), "sfd" (smart function dial), "rotary" (rd/sd)
HOTSPOTS = [
    # Top dials & levers
    (4.0, 19.5, 14.5, 10.5, "rect", "dial", "dial", "Mode dial (click or scroll)"),
    (55.2, 19.0, 14.0, 8.5, "rect", "sfd", "sfd", "Smart Function Dial (click or scroll)"),
    (59.5, 26.2, 8.8, 5.2, "rect", "toggle", "Live view", "Live View lever (click to toggle, L)"),
    (71.5, 25.0, 6.4, 5.2, "round", "key", "Release", "Shutter release (click/hold; Shift+click = Half press, S / Space)"),
    (78.0, 24.0, 12.2, 6.4, "rect", "rotary", "sd", "3rd Setting dial (left/right click or scroll)"),
    # Rear upper buttons & thumb dial
    (9.8, 31.2, 5.6, 7.4, "round", "key", "Erase", "Fx2 / Erase (Backspace)"),
    (60.4, 33.8, 12.8, 6.4, "rect", "rotary", "rd", "Rear E-Dial (left/right click or scroll)"),
    (75.3, 31.2, 5.8, 7.4, "round", "key", "AF/AE-L", "AF / AE-L (A)"),
    # Right side of LCD
    (71.1, 43.2, 5.4, 7.0, "round", "key", "Green", "Green button (G)"),
    (72.7, 52.8, 5.6, 7.0, "round", "key", "Playback", "Playback (P)"),
    # 4-way controller + OK
    (75.6, 63.3, 6.4, 5.8, "round", "key", "Up", "Up / ISO (ArrowUp)"),
    (71.2, 68.7, 5.0, 7.8, "round", "key", "Left", "Left / Flash (ArrowLeft)"),
    (76.1, 69.2, 5.4, 6.8, "round", "key", "OK", "OK (Enter)"),
    (81.3, 68.7, 5.0, 7.8, "round", "key", "Right", "Right / Drive (ArrowRight)"),
    (75.6, 76.1, 6.4, 5.8, "round", "key", "Down", "Down / WB (ArrowDown)"),
    # Bottom right
    (71.8, 82.6, 5.6, 7.2, "round", "key", "INFO", "INFO / Control Panel (I)"),
    (79.9, 82.6, 5.6, 7.2, "round", "key", "MENU", "MENU (M)"),
]

PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>Pentax KP emulator</title><style>
*{box-sizing:border-box}
body{background:#181a1d;color:#ddd;font:14px/1.4 system-ui,sans-serif;margin:14px auto;max-width:960px;padding:0 12px}
#camera{position:relative;width:100%;max-width:920px;margin:0 auto;user-select:none;-webkit-user-select:none;
  border-radius:10px;overflow:hidden;box-shadow:0 12px 36px rgba(0,0,0,.6);background:#2a2d33;aspect-ratio:905/695}
#camera>img.body{display:block;width:100%;height:100%;pointer-events:none}
#lcd{position:absolute;left:15.80%;top:48.92%;width:46.08%;height:39.86%;object-fit:fill;background:#000;
  border-radius:1px;image-rendering:auto;pointer-events:none}
.hs{position:absolute;border:2px solid transparent;background:transparent;cursor:pointer;padding:0;margin:0;
  transition:background .1s,border-color .1s,box-shadow .1s;color:#fff;font:600 11px/1 system-ui,sans-serif;
  display:flex;align-items:center;justify-content:center;text-shadow:0 1px 3px #000}
.hs.round{border-radius:50%}.hs.rect{border-radius:8px}
.hs:hover{border-color:rgba(255,190,40,.9);background:rgba(255,180,20,.18);box-shadow:0 0 12px rgba(255,170,0,.45)}
.hs.on{border-color:#ff9800;background:rgba(255,140,0,.38);box-shadow:0 0 14px rgba(255,140,0,.8)}
#camera.show-hs .hs{border-color:rgba(0,210,255,.65);background:rgba(0,180,255,.14)}
.hs .badge{display:none;background:rgba(0,0,0,.78);color:#ffd56b;padding:2px 5px;border-radius:4px;font-size:11px;white-space:nowrap}
.hs:hover .badge,#camera.show-hs .hs .badge,.hs.has-val .badge{display:inline-block}
#bar{display:flex;flex-wrap:wrap;gap:8px;align-items:center;margin:10px 0;padding:8px 10px;
  background:#23262b;border:1px solid #353942;border-radius:8px}
#bar button,#bar select{padding:5px 10px;background:#353942;color:#eee;border:1px solid #525866;border-radius:5px;cursor:pointer;font-size:13px}
#bar button:hover{background:#454b57}
#bar button.on{background:#c57000;border-color:#ffaa2b}
#bar label{display:inline-flex;align-items:center;gap:5px;font-size:13px}
.sep{width:1px;height:20px;background:#3f4450}
#status{margin:6px 0;font:12px/1.4 ui-monospace,monospace;color:#aab;white-space:pre-wrap}
small{color:#889}
</style></head><body>
<div id="camera">
  <img class="body" src="/body.jpg?v=2" alt="" onerror="this.hidden=true">
  <img id="lcd" src="/frame.png" alt="camera LCD">
</div>
<div id="bar">
  <label>Mode <select id="mode-dial"></select></label>
  <span>Front E-Dial <button onclick="turn('fd',-1)">−</button><button onclick="turn('fd',1)">+</button></span>
  <span>Rear E-Dial <button onclick="turn('rd',-1)">−</button><button onclick="turn('rd',1)">+</button></span>
  <span>3rd <button onclick="turn('sd',-1)">−</button><button onclick="turn('sd',1)">+</button></span>
  <label>SFD <select id="sfd-dial"></select></label>
  <span class="sep"></span>
  <button id="b-Half press">Half press (Space)</button>
  <button id="b-Release">Release (S)</button>
  <button id="b-RAW/Fx1">RAW/Fx1 (R)</button>
  <span class="sep"></span>
  <label><input type="checkbox" id="show-hs"> Show hotspots</label>
</div>
<div id="bar">
  <label>Live view source <select id="src"></select></label>
  <button id="src-refresh" title="rescan cameras and the media directory">Refresh</button>
  <input id="src-path" size="28" placeholder="path or /dev/videoN">
  <button id="src-set">Use</button>
  <label>Upload <input type="file" id="src-file" accept="image/*,video/*"></label>
  <span id="src-err" style="color:#f88"></span>
</div>
<div id="status">starting...</div>
<p><small>Click buttons directly on the Pentax KP body, scroll/click the dials, or use the keyboard (M=MENU, I=INFO, Arrows+Enter=D-pad/OK, P=Playback, L=Live view, G=Green, A=AF/AE-L, S=Shutter, Space=Half-press, Backspace=Erase).</small></p>
<script>
const BUTTONS = __BUTTONS__, DIALS = __DIALS__, HOTSPOTS = __HOTSPOTS__;
const cam = document.getElementById("camera"), modeSel = document.getElementById("mode-dial"), sfdSel = document.getElementById("sfd-dial");
const keymap = {}, held = new Set(), uiByLabel = {};
let postQ = Promise.resolve();
function post(url, body) {
  postQ = postQ.then(() => fetch(url, {method: "POST", body: JSON.stringify(body)}).catch(() => {}));
}
function regEl(label, el) { (uiByLabel[label] ||= []).push(el); }
function send(label, down) {
  if (down === held.has(label)) return;
  down ? held.add(label) : held.delete(label);
  for (const el of (uiByLabel[label] || [])) el.classList.toggle("on", down);
  post("/key", {name: label, down});
}
function setDial(name) { post("/dial", {dial: name}); }
function setSfd(pos) { post("/dial", {sfd: pos}); }
function turn(dial, steps) { post("/dial", {turn: dial, steps}); }
for (const name of DIALS) { const o = document.createElement("option"); o.value = o.textContent = name; modeSel.appendChild(o); }
for (let i = 0; i < 8; i++) { const o = document.createElement("option"); o.value = i; o.textContent = i; sfdSel.appendChild(o); }
modeSel.onchange = () => { modeSel.blur(); setDial(modeSel.value); };
sfdSel.onchange = () => { sfdSel.blur(); setSfd(Number(sfdSel.value)); };
for (const [label, _names, ks] of BUTTONS) {
  for (const k of ks) keymap[k] = label;
  const barBtn = document.getElementById("b-" + label);
  if (barBtn) {
    regEl(label, barBtn);
    barBtn.onpointerdown = e => { barBtn.setPointerCapture(e.pointerId); send(label, true); };
    barBtn.onpointerup = barBtn.onpointercancel = () => send(label, false);
  }
}
let modeBadge = null, sfdBadge = null;
for (const [l, t, w, h, shape, kind, target, title] of HOTSPOTS) {
  const b = document.createElement("button");
  b.type = "button";
  b.className = "hs " + shape;
  b.style.cssText = `left:${l}%;top:${t}%;width:${w}%;height:${h}%`;
  b.title = title;
  const badge = document.createElement("span");
  badge.className = "badge";
  badge.textContent = kind === "dial" ? "P" : kind === "sfd" ? "SFD" : target;
  b.appendChild(badge);
  if (kind === "key") {
    regEl(target, b);
    b.onpointerdown = e => {
      b.setPointerCapture(e.pointerId);
      const lbl = (target === "Release" && e.shiftKey) ? "Half press" : target;
      b._activeLbl = lbl;
      send(lbl, true);
    };
    b.onpointerup = b.onpointercancel = () => { if (b._activeLbl) { send(b._activeLbl, false); b._activeLbl = null; } };
  } else if (kind === "toggle") {
    regEl(target, b);
    b.onclick = () => send(target, !held.has(target));
  } else if (kind === "dial") {
    b.classList.add("has-val");
    modeBadge = badge;
    const step = d => { const i = (DIALS.indexOf(modeSel.value) + d + DIALS.length) % DIALS.length; modeSel.value = DIALS[i]; setDial(DIALS[i]); };
    b.onclick = e => { const r = b.getBoundingClientRect(); step(e.clientX - r.left < r.width / 2 ? -1 : 1); };
    b.onwheel = e => { e.preventDefault(); step(e.deltaY > 0 ? 1 : -1); };
  } else if (kind === "sfd") {
    sfdBadge = badge;
    const step = d => { const v = (Number(sfdSel.value) + d + 8) % 8; sfdSel.value = String(v); setSfd(v); };
    b.onclick = e => { const r = b.getBoundingClientRect(); step(e.clientX - r.left < r.width / 2 ? -1 : 1); };
    b.onwheel = e => { e.preventDefault(); step(e.deltaY > 0 ? 1 : -1); };
  } else if (kind === "rotary") {
    b.onclick = e => { const r = b.getBoundingClientRect(); turn(target, e.clientX - r.left < r.width / 2 ? -1 : 1); };
    b.onwheel = e => { e.preventDefault(); turn(target, e.deltaY > 0 ? -1 : 1); };
  }
  cam.appendChild(b);
}
document.getElementById("show-hs").onchange = e => cam.classList.toggle("show-hs", e.target.checked);
const pressedBy = {};
function key(e, down) {
  if (e.target && ["SELECT", "INPUT"].includes(e.target.tagName)) return;
  const k = e.type === "keydown" ? (e.shiftKey && e.key === "Enter" ? "Shift+Enter" : e.key) : null;
  const label = down ? keymap[k] : pressedBy[e.code];
  if (!label) return;
  e.preventDefault();
  if (label === "Live view") {
    if (down && !e.repeat) send(label, !held.has(label));
    return;
  }
  if (down) { if (e.repeat) return; pressedBy[e.code] = label; } else delete pressedBy[e.code];
  send(label, down);
}
addEventListener("keydown", e => key(e, true));
addEventListener("keyup", e => key(e, false));
addEventListener("blur", () => { for (const l of [...held]) if (l !== "Live view") send(l, false); });
const srcSel = document.getElementById("src"), srcErr = document.getElementById("src-err");
async function loadSources() {
  const s = await (await fetch("/sources")).json();
  srcSel.innerHTML = "";
  let known = false;
  for (const c of s.sources) {
    const o = document.createElement("option");
    o.value = c.spec; o.textContent = `${c.label} [${c.kind}]`; srcSel.appendChild(o);
    known ||= c.spec === s.current;
  }
  if (!known) { const o = document.createElement("option"); o.value = o.textContent = s.current; srcSel.appendChild(o); }
  srcSel.value = s.current;
  srcErr.textContent = s.error || "";
}
async function setSource(spec) {
  const r = await fetch("/source", {method: "POST", body: JSON.stringify({spec})});
  if (!r.ok) srcErr.textContent = (await r.json()).error;
  await loadSources();
}
srcSel.onchange = () => { srcSel.blur(); setSource(srcSel.value); };
document.getElementById("src-refresh").onclick = loadSources;
document.getElementById("src-set").onclick = () => { const p = document.getElementById("src-path").value.trim(); if (p) setSource(p); };
document.getElementById("src-file").onchange = async e => {
  const f = e.target.files[0];
  if (!f) return;
  const r = await fetch("/upload?name=" + encodeURIComponent(f.name), {method: "POST", body: f});
  e.target.value = "";
  if (r.ok) await setSource((await r.json()).spec); else srcErr.textContent = (await r.json()).error;
};
loadSources();
let frames = -1, streaming = false;
async function poll() {
  try {
    const s = await (await fetch("/state")).json();
    if (s.stream && !streaming) { streaming = true; document.getElementById("lcd").src = "/stream.mjpg"; }
    if (!streaming && s.frames !== frames) { frames = s.frames; document.getElementById("lcd").src = "/frame.png?" + frames; }
    if (s.dial && document.activeElement !== modeSel) { modeSel.value = s.dial; if (modeBadge) modeBadge.textContent = s.dial; }
    if (s.sfd !== undefined && document.activeElement !== sfdSel) { sfdSel.value = String(s.sfd); if (sfdBadge) sfdBadge.textContent = "SFD " + s.sfd; }
    if ((s.source_error || "") !== srcErr.textContent) srcErr.textContent = s.source_error || "";
    document.getElementById("status").textContent =
      `guest ${(s.guest_ms / 1000).toFixed(2)} s   speed ${s.speed ? s.speed.toFixed(2) + " s wall per guest s" : "-"}` +
      `   frames ${s.frames}   mode ${s.dial}${s.stop ? "\\nSTOPPED: " + s.stop : ""}\\nlog: ${s.log}`;
  } catch (e) { document.getElementById("status").textContent = "viewer not reachable"; }
  setTimeout(poll, 250);
}
poll();
</script></body></html>"""


class Viewer:
    """The web front end; this class runs a Python-emulator machine. emu/targets/qemu_view.py subclasses it for QEMU:
    it replaces `_run` and the `_hold`/`_later`/`_dial`/`_sfd`/`_turn`/`_now` and state hooks."""

    def __init__(self, machine, png_path, board=None):
        self.m, self.png_path = machine, Path(png_path)
        self.board = machine.board if board is None else board   # live-view source and media folder live here
        self.events = queue.Queue()          # (key name, pressed), applied by the run thread
        self.frames, self.png = 0, b""
        self.stream = None                   # an object with wait(last) -> (count, jpeg): enables /stream.mjpg
        self.speed, self.stop_reason = None, None
        self.pressed_at, self.gen = {}, {}   # keep every quick click down for at least MIN_HOLD_MS
        self.quit = threading.Event()
        self.thread = threading.Thread(target=self._run, daemon=True)

    # what the run thread does to the machine (guest time in ms)
    def _now(self):
        return self.m.now_ms

    def _later(self, ms, fn):
        self.m.at(ms, fn)

    def _hold(self, name, down):
        keys.hold(self.m, name, down)

    def _dial(self, code):
        keys.dial(self.m, code)

    def _sfd(self, pos):
        keys.sfd(self.m, pos)

    def _turn(self, name, steps):
        keys.turn(self.m, name, steps)

    def _apply_events(self):
        pressed_at, gen = self.pressed_at, self.gen
        while not self.events.empty():
            kind, *args = self.events.get()
            if kind == "key":
                name, down = args
                if down:
                    gen[name] = gen.get(name, 0) + 1
                    pressed_at[name] = self._now()
                    self._hold(name, True)
                else:
                    min_ms = MIN_HOLD_SHUTTER_MS if name == "swr" or (name == "sws" and self._now() - pressed_at.get("swr", -1e9) < MIN_HOLD_SHUTTER_MS) else MIN_HOLD_MS
                    remain = min_ms - (self._now() - pressed_at.get(name, -1e9))
                    if remain > 0:
                        g = gen.get(name, 0)
                        self._later(remain, lambda n=name, g=g: gen.get(n) == g and self._hold(n, False))
                    else:
                        self._hold(name, False)
            elif kind == "dial":
                self._dial(*args)
            elif kind == "sfd":
                self._sfd(*args)
            elif kind == "turn":
                self._turn(*args)

    def _run(self):
        m, disp = self.m, self.m.dev["disp"]
        mark = (time.monotonic(), m.now_ms)
        while not self.quit.is_set():
            self._apply_events()
            reason = m.run(ms=STEP_MS)
            if disp.frames != self.frames:
                self.png, self.frames = self.png_path.read_bytes(), disp.frames
            now = (time.monotonic(), m.now_ms)
            if now[1] - mark[1] >= 500:      # speed over the last half second of guest time
                self.speed = (now[0] - mark[0]) / (now[1] - mark[1]) * 1000
                mark = now
            if not reason.startswith("time"):
                self.stop_reason = reason
                print(f"stop: {reason}", flush=True)
                return

    def _dial_name(self):
        return self.m.dev["cc_keys"].dial_name

    def _sfd_pos(self):
        return self.m.dev["cc_keys"].sfd_pos

    def _last_log(self):
        return self.m.log[-1] if self.m.log else ""

    def frame_png(self):
        return self.png

    def source_state(self):
        """(spec, error) of the live-view source."""
        src = framesource.current(self.board)
        return src.spec, src.error

    def select_source(self, spec):
        """Switch the live-view source; raises ValueError (bad spec) or TypeError; returns the spec."""
        return framesource.select(self.board, spec).spec

    def media_folder(self):
        """Where uploads go; created on first use."""
        return Path(self.board.setdefault("media_dir", tempfile.mkdtemp(prefix="kpemu-media-")))

    def state(self):
        spec, error = self.source_state()
        return {"guest_ms": round(self._now(), 1), "speed": self.speed, "frames": self.frames,
                "dial": self._dial_name(), "sfd": self._sfd_pos(),
                "log": self._last_log(), "stop": self.stop_reason,
                "source": spec, "source_error": error, "stream": self.stream is not None}

    def sources(self):
        spec, error = self.source_state()
        return {"current": spec, "error": error,
                "sources": framesource.list_sources(self.board.get("media_dir"))}

    def handler(self):
        viewer = self
        dial_names = [name for name, _ in DIAL_POSITIONS]
        body_bytes = BODY_IMAGE.read_bytes() if BODY_IMAGE.is_file() else b""

        class Handler(BaseHTTPRequestHandler):
            def _send(self, code, body, kind="application/json", cache="no-store"):
                self.send_response(code)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", cache)
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                path = self.path.split("?")[0]
                if path == "/":
                    page = (PAGE.replace("__BUTTONS__", json.dumps(BUTTONS))
                                .replace("__DIALS__", json.dumps(dial_names))
                                .replace("__HOTSPOTS__", json.dumps(HOTSPOTS)))
                    self._send(200, page.encode(), "text/html; charset=utf-8")
                elif path == "/body.jpg" and body_bytes:
                    self._send(200, body_bytes, "image/jpeg", cache="public, max-age=3600")
                elif path == "/frame.png" and (png := viewer.frame_png()):
                    self._send(200, png, "image/png")
                elif path == "/stream.mjpg" and viewer.stream:
                    self._mjpeg()
                elif path == "/sources":
                    self._send(200, json.dumps(viewer.sources()).encode())
                elif path == "/state":
                    self._send(200, json.dumps(viewer.state()).encode())
                else:
                    self._send(404, b'{"error": "not found"}')

            def _mjpeg(self):
                self.send_response(200)
                self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=kpframe")
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                last = 0
                try:
                    # Chrome paints a part only once the next part's headers arrive (a still picture waited for the
                    # 1 s repeat): the boundary and headers of the next part go right after each frame
                    part = b"--kpframe\r\nContent-Type: image/jpeg\r\n\r\n"
                    self.wfile.write(part)
                    while not viewer.quit.is_set():
                        last, jpeg = viewer.stream.wait(last)
                        if jpeg:
                            self.wfile.write(jpeg + b"\r\n" + part)
                            self.wfile.flush()
                except OSError:   # the page went away
                    pass

            def do_POST(self):
                if self.path.startswith("/upload"):
                    return self._upload()
                try:
                    body = json.loads(self.rfile.read(min(int(self.headers.get("Content-Length", 0)), 1024)))
                except ValueError:
                    return self._send(400, b'{"error": "bad json"}')
                if self.path == "/key":
                    try:
                        name, down = body["name"], bool(body["down"])
                        names = _BY_LABEL.get(name) or ([name] if name in keys.NAMES else None)
                    except (KeyError, TypeError):
                        names = None
                    if not names:
                        return self._send(400, b'{"error": "want POST /key {\\"name\\": ..., \\"down\\": true|false}"}')
                    for n in names:
                        viewer.events.put(("key", n, down))
                    return self._send(200, b'{"ok": true}')
                if self.path == "/dial":
                    try:
                        if "dial" in body:
                            code = parse_dial(body["dial"])
                            viewer.events.put(("dial", code))
                        elif "sfd" in body:
                            pos = int(body["sfd"])
                            if not (0 <= pos <= 7):
                                raise ValueError
                            viewer.events.put(("sfd", pos))
                        elif "turn" in body and body["turn"] in keys.ROTARY:
                            viewer.events.put(("turn", body["turn"], int(body.get("steps", 1))))
                        else:
                            raise ValueError
                    except (ValueError, TypeError, SystemExit):
                        return self._send(400, b'{"error": "want POST /dial {\\"dial\\": ...} or {\\"sfd\\": 0..7} or {\\"turn\\": \\"fd|rd|sd\\", \\"steps\\": N}"}')
                    return self._send(200, b'{"ok": true}')
                if self.path == "/source":
                    try:
                        spec = viewer.select_source(body["spec"])
                    except (KeyError, TypeError, ValueError) as e:
                        return self._send(400, json.dumps({"error": f"bad source: {e}"}).encode())
                    return self._send(200, json.dumps({"ok": True, "spec": spec}).encode())
                return self._send(400, b'{"error": "unknown endpoint"}')

            def _upload(self):
                name = Path(parse_qs(urlparse(self.path).query).get("name", [""])[0]).name
                size = int(self.headers.get("Content-Length", 0))
                if Path(name).suffix.lower() not in framesource.VIDEO_EXT | framesource.IMAGE_EXT or not 0 < size <= MAX_UPLOAD:
                    return self._send(400, b'{"error": "want an image or video file up to 500 MB"}')
                folder = viewer.media_folder()
                folder.mkdir(parents=True, exist_ok=True)
                target = folder / name
                with target.open("wb") as f:
                    left = size
                    while left:
                        chunk = self.rfile.read(min(left, 1 << 20))
                        if not chunk:
                            break
                        f.write(chunk)
                        left -= len(chunk)
                return self._send(200, json.dumps({"ok": True, "spec": str(target)}).encode())

            def log_message(self, *args):     # no line per request
                pass

        return Handler

    def serve(self, port=8765, ready=None):
        """Run the machine and serve until Ctrl-C or `self.quit`; `ready(server)` is called once listening."""
        server = ThreadingHTTPServer(("127.0.0.1", port), self.handler())
        self.thread.start()
        print(f"viewer: http://127.0.0.1:{server.server_port}/  (Ctrl-C to stop)", flush=True)
        if ready:
            ready(server)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
        finally:
            self.quit.set()
            server.server_close()
            self.thread.join()
        return 0
