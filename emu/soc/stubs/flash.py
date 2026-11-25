"""NAND sector store: what `CFlashMemoryService` reads and writes through `CNandFlashDriver`.

The flash memory service keeps user settings, the camera log, Wi-Fi data and the adjustment
records in raw 512-byte sectors (0x100, 0x180, 0x1c0, 0x1102...), outside the FAT drives. Its
records carry a name and checks; when a record is missing it loads the backup file from B: or
E: (files.py) instead. So an empty store is a valid start: the firmware then takes everything
from `res/B` and `res/E`.

The store is one host file. Default: a temporary file, new at every start, so runs repeat.
`--set flash=FILE` keeps it in FILE (created when missing): what the firmware saved is there
on the next run, and it then stops reading the backup files.

A new store holds one record, USER_DATA, so the camera starts as one that was set up once.
Without it the firmware copies its built-in defaults (`CUserDataInfo`), in which the
initial-setup flags are not set, and the GUI opens the first-boot screens (modes 148, 149, 129)
instead of the shooting screen. The record is those same defaults with the three flags set.
A record is a 32-byte header holding its name, then the data (reader: 0x40330b30).
"""
import tempfile
from pathlib import Path

READ = 0x4062D378    # (partition, sector, count, buf) -> 0
WRITE = 0x4062D47C   # same arguments
SECTOR = 512
# shortcut: the partition argument is ignored. Every caller found passes 0 (absolute sectors);
# honour it if the two partition methods of the driver (0x40357abc, 0x40357b94) get a caller.
USER_DATA_SECTOR, USER_DATA_DEFAULTS, USER_DATA_SIZE = 0x100, 0x40F593D4, 0x58C8
# (inferred) initial-setup flags read by the GUI at start (getters 0x4070BDB0, 0x4071B244, 0x4071B264)
SET_UP, SETUP_FLAGS = 0xA55A5AA5, (0x08, 0x0C, 0x20)


def user_data(machine):
    data = bytearray(machine.read(USER_DATA_DEFAULTS, USER_DATA_SIZE))
    for off in SETUP_FLAGS:
        data[off:off + 4] = SET_UP.to_bytes(4, "little")
    return b"USER_DATA".ljust(32, b"\0") + data


def install(machine):
    path = machine.board.get("flash")
    if path:
        Path(path).touch()
    store = open(path, "r+b") if path else tempfile.TemporaryFile()
    if store.seek(0, 2) == 0:
        store.seek(USER_DATA_SECTOR * SECTOR)
        store.write(user_data(machine))

    def read(cpu):
        size = cpu.arg(2) * SECTOR
        store.seek(cpu.arg(1) * SECTOR)
        machine.write(cpu.arg(3), store.read(size).ljust(size, b"\0"))  # never written: zeros
        return 0

    def write(cpu):
        store.seek(cpu.arg(1) * SECTOR)
        store.write(machine.read(cpu.arg(3), cpu.arg(2) * SECTOR))
        store.flush()
        return 0

    dc = machine.cpus[0]
    dc.stub(READ, read)
    dc.stub(WRITE, write)
