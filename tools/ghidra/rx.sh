#!/bin/sh
# Ghidra headless for unpacked/subcpu.bin (Renesas RX113, RXv1): import + analysis + export to unpacked/decomp-rx/.
#   tools/ghidra/rx.sh          install the RX module if missing, import (replaces the program), analyze, export
#   tools/ghidra/rx.sh update   re-apply tools/ghidra/rx113-names.txt and re-export
# Ghidra 12.2 has no RX processor; the SLEIGH-only module from redballoonsecurity/rx-proc-ghidra (pinned commit)
# is copied into Ghidra/Processors/RX and compiled. Language RX:LE:32:RXv2 decodes RXv1.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
G=$(ls -d "$ROOT"/ext/ghidra_*_PUBLIC | tail -1)
RX_REPO=https://github.com/redballoonsecurity/rx-proc-ghidra.git
RX_COMMIT=fe07508ba3530c352e02b95385237eef46a68663
if [ ! -f "$G/Ghidra/Processors/RX/data/languages/rx62t.sla" ]; then
  SRC="$ROOT/ext/dl/rx-proc-ghidra"
  [ -d "$SRC" ] || git clone -q "$RX_REPO" "$SRC"
  git -C "$SRC" checkout -q "$RX_COMMIT"
  mkdir -p "$G/Ghidra/Processors/RX"
  cp -r "$SRC/data" "$SRC/Module.manifest" "$G/Ghidra/Processors/RX/"
  (cd "$G/Ghidra/Processors/RX/data/languages" && "$G/support/sleigh" rx62t.slaspec rx62t.sla)
fi
mkdir -p "$ROOT/ext/ghidra-proj"
if [ "$1" = update ]; then
  set -- -process subcpu.bin -noanalysis
else
  set -- -import "$ROOT/unpacked/subcpu.bin" -overwrite -loader BinaryLoader -loader-baseAddr 0xfffe0000 \
    -processor RX:LE:32:RXv2
fi
rm -rf "$ROOT/unpacked/decomp-rx"
exec "$G/support/analyzeHeadless" "$ROOT/ext/ghidra-proj" kp "$@" -scriptPath "$ROOT/tools/ghidra" \
  -preScript RxSetup.java "$ROOT/tools/ghidra/rx113-names.txt" -postScript KpExport.java "$ROOT/unpacked/decomp-rx"
