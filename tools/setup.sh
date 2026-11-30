#!/bin/sh
# `./kp setup`: everything the emulator needs, re-runnable (each step is skipped when already done).
#   1. host tools  2. .venv with unicorn + capstone  3. stock fw 1.31 from download/  4. unpacked/  5. QEMU build
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
FW_SHA=6c3cb0301b4d06b315f39c934d7b0b1dd963e1960861bb3a628008fb69734bb3   # fwdc232b.bin, KP fw 1.31
QEMU_BIN=ext/qemu/build/qemu-system-arm

missing=""
for c in python3 git ffmpeg magick ninja pkg-config cc; do
    command -v "$c" >/dev/null 2>&1 || missing="$missing $c"
done
for p in glib-2.0 pixman-1 libjpeg; do
    pkg-config --exists "$p" 2>/dev/null || missing="$missing $p(dev)"
done
if [ -n "$missing" ]; then
    echo "missing:$missing"
    echo "  Arch:   sudo pacman -S --needed python git ffmpeg imagemagick ninja pkgconf base-devel glib2 pixman gtk3 libjpeg-turbo"
    echo "  Debian: sudo apt install python3-venv git ffmpeg imagemagick ninja-build pkg-config build-essential libjpeg-dev libglib2.0-dev libpixman-1-dev libgtk-3-dev"
    exit 1
fi
echo "ok  host tools"

if ! .venv/bin/python -c "import unicorn, capstone" 2>/dev/null; then
    python3 -m venv .venv
    .venv/bin/pip install -q "unicorn==2.1.4" "capstone==5.0.9"
fi
echo "ok  .venv (unicorn, capstone)"

if [ ! -f download/fwdc232b.bin ]; then
    if [ -f download/kp_v131.zip ]; then
        .venv/bin/python -I -c "import zipfile; zipfile.ZipFile('download/kp_v131.zip').extract('fwdc232b.bin', 'download')"
    else
        echo "missing download/kp_v131.zip: download PENTAX KP firmware 1.31 from Ricoh Imaging's support site"
        echo "  and save the zip (or fwdc232b.bin) in $ROOT/download/, then run ./kp setup again"
        exit 1
    fi
fi
[ "$(sha256sum download/fwdc232b.bin | cut -d' ' -f1)" = "$FW_SHA" ] || { echo "download/fwdc232b.bin is not stock fw 1.31 (sha256)"; exit 1; }
echo "ok  download/fwdc232b.bin (stock 1.31)"

if [ ! -f unpacked/main.bin ]; then
    .venv/bin/python -I tools/pfw.py unpack download/fwdc232b.bin unpacked > unpacked.log
fi
echo "ok  unpacked/"

# build.sh is incremental: clone once (network), then seconds when qemu/ changed
if [ ! -x "$QEMU_BIN" ] || [ -n "$(find qemu -newer "$QEMU_BIN" -print -quit)" ]; then
    tools/qemu/build.sh
fi
echo "ok  $QEMU_BIN"

[ -f ext/dl/doom1.wad ] || echo "--  optional: ext/dl/doom1.wad (shareware DOOM1.WAD) for ./kp app doom"
echo "ready: ./kp view   (then open http://127.0.0.1:8765/)"
