#!/usr/bin/env python3
"""Zero-dependency local preview server for KP Studio UI mockup.

Serves studio/web/ at / and maps real captured Pentax KP screenshots from ext/
plus emu/soc/kp_rear.jpg so WebGL2 shaders run cleanly without file:// CORS issues.
"""
import argparse
import mimetypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WEB_DIR = ROOT / "studio/web"
EXT_DIR = ROOT / "ext"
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
        if rel.startswith("/samples/"):
            name = Path(rel[len("/samples/"):]).name
            return self._serve_file(EXT_DIR / name)
        cand = (WEB_DIR / rel.lstrip("/")).resolve()
        if str(cand).startswith(str(WEB_DIR.resolve())):
            return self._serve_file(cand)
        self.send_error(404, "not found")


def main():
    ap = argparse.ArgumentParser(description="Preview KP Studio UI mockup")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8787)
    args = ap.parse_args()
    srv = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"KP Studio mockup running at http://{args.host}:{args.port}/", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
