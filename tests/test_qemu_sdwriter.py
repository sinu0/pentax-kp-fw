"""tests/test_soc_sdwriter.py on QEMU: the SD Writer on the generic SDHCI (a card from emu/soc/fatimage.py) and the kp-nandc
model, then a boot from the NAND file (skips without a build)."""
import os
import runpy
import sys
from pathlib import Path

if not Path(os.environ.get("KP_QEMU", Path(__file__).resolve().parents[1] / "ext/qemu/build/qemu-system-arm")).exists():
    print("skip")
    sys.exit()
os.environ["KP_BACKEND"] = "qemu"
runpy.run_path(str(Path(__file__).with_name("test_soc_sdwriter.py")), run_name="__main__")
