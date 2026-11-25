"""NAND sector store: what `CFlashMemoryService` reads and writes through `CNandFlashDriver`.

The flash memory service keeps user settings, the camera log, Wi-Fi data and the adjustment
records in raw 512-byte sectors (0x100, 0x180, 0x1c0, 0x1102...), outside the FAT drives. Its
records carry a name and checks; when a record is missing it loads the backup file from B: or
E: (files.py) instead. So an empty store is a valid start: the firmware then takes everything
from `res/B` and `res/E`.

The store is one host file. Default: a temporary file, empty at every start, so runs repeat.
`--set flash=FILE` keeps it in FILE (created when missing): what the firmware saved is there
on the next run, and it then stops reading the backup files.
"""
import tempfile
from pathlib import Path

READ = 0x4062D378    # (partition, sector, count, buf) -> 0
WRITE = 0x4062D47C   # same arguments
SECTOR = 512
# shortcut: the partition argument is ignored. Every caller found passes 0 (absolute sectors);
# honour it if the two partition methods of the driver (0x40357abc, 0x40357b94) get a caller.


def install(machine):
    path = machine.board.get("flash")
    if path:
        Path(path).touch()
    store = open(path, "r+b") if path else tempfile.TemporaryFile()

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
