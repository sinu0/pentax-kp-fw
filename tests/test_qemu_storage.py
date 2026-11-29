"""QEMU: a byte of res/B/Mode.bin (given its real size, 128) and of res/B/LogData.bin reaches the firmware (the files stub,
qemu/hw/misc/kp-stub-files.c): both files are opened at start-up and their contents are found in guest RAM, edited byte
included. Skips without a QEMU build."""
import shutil
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from emu.targets.qemu import QEMU, Session  # noqa: E402

SRC = ROOT / "unpacked"
RAM, RAM_SIZE = 0x40000000, 0x10000000   # the first 256 MB


def ram_dump(q, path):
    q.qmp.call("pmemsave", val=RAM, size=RAM_SIZE, filename=str(path))
    return Path(path).read_bytes()


def run(tmp, mode_byte, log_byte):
    root = Path(tmp) / "fw"
    shutil.rmtree(root, ignore_errors=True)
    (root).mkdir()
    (root / "main.bin").symlink_to(SRC / "main.bin")
    shutil.copytree(SRC / "res", root / "res", symlinks=True)
    mode = bytearray((i * 7 + 3) & 0xFF for i in range(128)); mode[5] = mode_byte
    log = bytearray((SRC / "res/B/LogData.bin").read_bytes()); log[7] = log_byte
    (root / "res/B/Mode.bin").unlink(missing_ok=True)
    (root / "res/B/Mode.bin").write_bytes(mode)
    (root / "res/B/LogData.bin").unlink(missing_ok=True)
    (root / "res/B/LogData.bin").write_bytes(log)
    with Session(root=root) as q:
        assert q.wait(r"New Mode Id 1$", 10_000), q.text()[-1500:]
        opens = [t for _, t in q.log if t.startswith("qemu: files: open B:")]
        assert any("Mode.bin" in o and "128 bytes" in o for o in opens) and any("LogData.bin" in o for o in opens), opens
        ram = ram_dump(q, Path(tmp) / "ram.bin")
    return mode, log, ram


def main():
    if not QEMU.exists():
        print(f"skip: {QEMU} is missing (tools/qemu/build.sh)")
        return
    with tempfile.TemporaryDirectory() as tmp:
        for mb, lb in ((5, 0xAA), (0x77, 0xBB)):
            mode, log, ram = run(tmp, mb, lb)
            assert ram.find(bytes(mode)) >= 0, f"Mode.bin (byte 5 = {mb:#x}) is not in RAM"
            assert ram.find(bytes(log)) >= 0, f"LogData.bin (byte 7 = {lb:#x}) is not in RAM"
    print("ok")


if __name__ == "__main__":
    main()
