#!/bin/sh
# Ghidra headless for unpacked/main.bin: import + analyze + export pseudo-C to unpacked/decomp/.
#   tools/ghidra/run.sh          full import into ext/ghidra-proj (replaces the program), analysis, export
#   tools/ghidra/run.sh update   re-apply unpacked/symbols.txt to the analyzed program and re-export
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
G=$(ls -d "$ROOT"/ext/ghidra_*_PUBLIC | tail -1)
export GHIDRA_HEADLESS_MAXMEM="${GHIDRA_HEADLESS_MAXMEM:-8G}"
mkdir -p "$ROOT/ext/ghidra-proj"
if [ "$1" = update ]; then
  set -- -process main.bin -noanalysis
else
  set -- -import "$ROOT/unpacked/main.bin" -overwrite -loader BinaryLoader -loader-baseAddr 0x40000000 -processor ARM:LE:32:v7
fi
rm -rf "$ROOT/unpacked/decomp"
exec "$G/support/analyzeHeadless" "$ROOT/ext/ghidra-proj" kp "$@" -scriptPath "$ROOT/tools/ghidra" \
  -preScript KpSetup.java "$ROOT/unpacked/symbols.txt" -postScript KpExport.java "$ROOT/unpacked/decomp"
