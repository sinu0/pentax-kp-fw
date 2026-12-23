"""MJPEG recorder, second part: pre-record and clips on movement (the steps are in test_qemu_mjpeg.py)."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tests.test_qemu_mjpeg import main  # noqa: E402

if __name__ == "__main__":
    main("run_prerec_steps", "run_motion_steps")
