"""MJPEG recorder, third part: the sound track (the steps are in test_qemu_mjpeg.py)."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from tests.test_qemu_mjpeg import main  # noqa: E402

if __name__ == "__main__":
    main("run_sound_steps")
