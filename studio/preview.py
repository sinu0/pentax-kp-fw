#!/usr/bin/env python3
"""Zero-dependency static server for studio/web/ (no camera, no WebSockets).

Open http://127.0.0.1:8787/?demo to run the UI on its built-in demo feed. Every
/api/* call answers 503 like the real server without a camera
(docs/kp-studio-api.md); the real server is studio/server.
"""
import argparse
import json
import mimetypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WEB_DIR = ROOT / "studio/web"
BODY_JPG = ROOT / "emu/soc/kp_rear.jpg"


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def _serve_file(self, path: Path):
        if not path.is_file():
            self.send_error(404, "not found")
            return
        ctype, _ = mimetypes.guess_type(str(path))
        data = path.read_bytes()
        self.send_response(200)
        self.send_header("Content-Type", ctype or "application/octet-stream")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        rel = self.path.split("?", 1)[0]
        if rel == "/" or rel == "/index.html":
            return self._serve_file(WEB_DIR / "index.html")
        if rel == "/body.jpg":
            return self._serve_file(BODY_JPG)
        if rel.startswith("/api/"):
            data = json.dumps({"ok": False, "error": "preview server: no camera (studio/server serves the API)"}).encode()
            self.send_response(503)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return
        cand = (WEB_DIR / rel.lstrip("/")).resolve()
        if cand.is_relative_to(WEB_DIR.resolve()):
            return self._serve_file(cand)
        self.send_error(404, "not found")

    do_POST = do_GET


def main():
    ap = argparse.ArgumentParser(description="Serve the Prism Studio web UI (kp-studio) without the camera")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8787)
    args = ap.parse_args()
    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"Prism Studio UI at http://{args.host}:{args.port}/?demo", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
