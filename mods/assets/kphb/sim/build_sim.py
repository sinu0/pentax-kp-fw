"""Build the KPx launcher preview: menu.c + sim.c -> menu.wasm (clang and wasm-ld, LLVM's WebAssembly target).

    python mods/assets/kphb/sim/build_sim.py [OUT.wasm]     # default: mods/assets/kphb/sim/menu.wasm

The page that shows it is in the KPx repository (launcher/); copy menu.wasm there.
"""
import shutil
import subprocess
import sys
from pathlib import Path

DIR = Path(__file__).resolve().parent


def tool(name):
    for d in ("/opt/homebrew/opt/llvm/bin", "/opt/homebrew/opt/lld/bin", "/usr/local/opt/llvm/bin", "/usr/bin"):
        if (Path(d) / name).exists():
            return str(Path(d) / name)
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"{name} not found (install LLVM with the WebAssembly target and lld)")
    return found


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else DIR / "menu.wasm"
    obj = DIR / "sim.o"
    subprocess.run([tool("clang"), "--target=wasm32", "-O2", "-ffreestanding", "-nostdlib", "-fno-builtin",
                    "-Wall", "-Wno-unused-function", "-I", str(DIR.parent), "-c", str(DIR / "sim.c"), "-o", str(obj)],
                   check=True)
    subprocess.run([tool("wasm-ld"), "--no-entry", "--export-dynamic", "--initial-memory=16777216",
                    "-z", "stack-size=262144", "--strip-all", str(obj), "-o", str(out)], check=True)
    obj.unlink()
    print(f"built {out} ({out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
