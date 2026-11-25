"""tests/test_soc_lens_dials.py on QEMU: the same checks, driven by qom-set on /machine/kp-keys (skips without a build)."""
import os
import runpy
import sys
from pathlib import Path

if not Path(os.environ.get("KP_QEMU", Path(__file__).resolve().parents[1] / "ext/qemu/build/qemu-system-arm")).exists():
    print("skip")
    sys.exit()
os.environ["KP_BACKEND"] = "qemu"
runpy.run_path(str(Path(__file__).with_name("test_soc_lens_dials.py")), run_name="__main__")
