"""Live viewer: run a level-2 machine continuously and show its LCD in a local web page.

    kpemu.py soc view [--port 8765] [soc run options]      # then open http://127.0.0.1:8765/

The machine runs in a background thread in steps of STEP_MS guest time. The display device
writes each new LCD frame to `board["png"]` (a temporary file unless --png is given); after a
step the viewer picks it up. Key events from the page are queued and applied between steps.

    GET  /           the page (inline JS/CSS)
    GET  /frame.png  the latest frame
    GET  /state      JSON: guest_ms, speed (wall s per guest s), frames, log (last line), stop
    POST /key        JSON {"name": "menu", "down": true}; name is a BUTTONS label or a key name

The mode dial is not modelled while running (emu/soc/keys.py); set it at start with --set dial=.
"""
import json
import queue
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from emu.soc import keys

STEP_MS = 20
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
]
_BY_LABEL = {label: names for label, names, _ in BUTTONS}

PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>Pentax KP emulator</title><style>
body{background:#222;color:#ddd;font:14px sans-serif;margin:16px}
img{display:block;max-width:100%;width:720px;aspect-ratio:3/2;background:#000;image-rendering:pixelated}
#status{margin:8px 0;font-family:monospace;white-space:pre-wrap}
button{margin:2px;padding:8px 12px;background:#444;color:#eee;border:1px solid #666;border-radius:4px}
button.on{background:#a60}small{color:#999}
</style></head><body>
<img id="lcd" src="/frame.png" alt="camera LCD"><div id="status">starting...</div><div id="panel"></div>
<p><small>Hold a key or button to keep it pressed. The mode dial is fixed at start (--set dial=).</small></p>
<script>
const BUTTONS = __BUTTONS__, keymap = {}, held = new Set();
const panel = document.getElementById("panel");
function send(label, down) {
  if (down === held.has(label)) return;
  down ? held.add(label) : held.delete(label);
  document.getElementById("b-" + label).classList.toggle("on", down);
  fetch("/key", {method: "POST", body: JSON.stringify({name: label, down})});
}
for (const [label, names, ks] of BUTTONS) {
  const b = document.createElement("button");
  b.id = "b-" + label;
  b.textContent = label + " (" + ks.filter(k => k.length > 1 || k === k.toLowerCase())
                                    .map(k => k === " " ? "Space" : k).join(", ") + ")";
  b.onpointerdown = e => { b.setPointerCapture(e.pointerId); send(label, true); };
  b.onpointerup = b.onpointercancel = () => send(label, false);
  panel.appendChild(b);
  for (const k of ks) keymap[k] = label;
}
const pressedBy = {};
function key(e, down) {
  const k = e.type === "keydown" ? (e.shiftKey && e.key === "Enter" ? "Shift+Enter" : e.key) : null;
  const label = down ? keymap[k] : pressedBy[e.code];
  if (!label) return;
  e.preventDefault();
  if (down) { if (e.repeat) return; pressedBy[e.code] = label; } else delete pressedBy[e.code];
  send(label, down);
}
addEventListener("keydown", e => key(e, true));
addEventListener("keyup", e => key(e, false));
addEventListener("blur", () => { for (const l of [...held]) send(l, false); });
let frames = -1;
async function poll() {
  try {
    const s = await (await fetch("/state")).json();
    if (s.frames !== frames) { frames = s.frames; document.getElementById("lcd").src = "/frame.png?" + frames; }
    document.getElementById("status").textContent =
      `guest ${(s.guest_ms / 1000).toFixed(2)} s   speed ${s.speed ? s.speed.toFixed(2) + " s wall per guest s" : "-"}` +
      `   frames ${s.frames}${s.stop ? "\\nSTOPPED: " + s.stop : ""}\\nlog: ${s.log}`;
  } catch (e) { document.getElementById("status").textContent = "viewer not reachable"; }
  setTimeout(poll, 250);
}
poll();
</script></body></html>"""


class Viewer:
    def __init__(self, machine, png_path):
        self.m, self.png_path = machine, Path(png_path)
        self.events = queue.Queue()          # (key name, pressed), applied by the run thread
        self.frames, self.png = 0, b""
        self.speed, self.stop_reason = None, None
        self.quit = threading.Event()
        self.thread = threading.Thread(target=self._run, daemon=True)

    def _run(self):
        m, disp = self.m, self.m.dev["disp"]
        mark = (time.monotonic(), m.now_ms)
        while not self.quit.is_set():
            while not self.events.empty():
                keys.hold(m, *self.events.get())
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

    def state(self):
        return {"guest_ms": round(self.m.now_ms, 1), "speed": self.speed, "frames": self.frames,
                "log": self.m.log[-1] if self.m.log else "", "stop": self.stop_reason}

    def handler(self):
        viewer = self

        class Handler(BaseHTTPRequestHandler):
            def _send(self, code, body, kind="application/json"):
                self.send_response(code)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)

            def do_GET(self):
                path = self.path.split("?")[0]
                if path == "/":
                    self._send(200, PAGE.replace("__BUTTONS__", json.dumps(BUTTONS)).encode(), "text/html; charset=utf-8")
                elif path == "/frame.png" and viewer.png:
                    self._send(200, viewer.png, "image/png")
                elif path == "/state":
                    self._send(200, json.dumps(viewer.state()).encode())
                else:
                    self._send(404, b'{"error": "not found"}')

            def do_POST(self):
                try:
                    body = json.loads(self.rfile.read(min(int(self.headers.get("Content-Length", 0)), 1024)))
                    name, down = body["name"], bool(body["down"])
                    names = _BY_LABEL.get(name) or ([name] if name in keys.NAMES else None)
                except (ValueError, KeyError, TypeError):
                    names = None
                if self.path != "/key" or not names:
                    return self._send(400, b'{"error": "want POST /key {\\"name\\": ..., \\"down\\": true|false}"}')
                for n in names:
                    viewer.events.put((n, down))
                self._send(200, b'{"ok": true}')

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
