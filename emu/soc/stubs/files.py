r"""Files: `FatFileSystemWrapper` serves host files instead of FAT volumes on the NAND.

`FileSystemService` (the file service: locator 0x4073f0c0, package +0x10) keeps one file-system
object per mounted drive and passes every call on to it. For the NAND drives and FAT cards that
object is `FatFileSystemWrapper` (vtable 0x40e17768), whose methods each call one function of
the FAT library and note the error. Those methods are replaced here, so `FileSystemService`
itself (drive table, handles, mutexes, last error) still runs, and the FAT library is never
asked to read a sector. Where a method builds C++ objects from the library's answer (file
information, directory search), only its inner helper is replaced.

Host directories:
    A:, B:, E:   <root>/res/A, B, E. The first write to a drive copies it to a temporary
                 directory and continues there: the resource files are never changed.
    C:           `--set sdcard=DIR`, used in place. Without the option the drive is empty.
    other        an empty temporary directory.
Names are matched without regard to case, as on FAT. File times are fixed, so a run does not
depend on when the files were unpacked.

Log lines: `files: open B:\LogData.bin (read) -> 0, 256 bytes`, and one line for every failed
open, every change (delete, mkdir) and every call of a method that is not implemented.
"""
import fnmatch
import os
import shutil
import struct
import tempfile
from pathlib import Path

# FatFileSystemWrapper methods: (this, ...) -> 1 ok / 0 failed, error code in this+8
OPEN = 0x4041EC34        # (path, mode, &handle)
CLOSE = 0x4041ED18       # (handle)
READ = 0x4041ED68        # (handle, buf, size); a short read at the end of the file is ok
WRITE = 0x4041EDF4       # (handle, buf, size)
SEEK = 0x4041EE78        # (handle, offset, whence)
TELL = 0x4041FDC8        # (handle, &position)
DELETE = 0x4041EF00      # (path)
MKDIR = 0x4041EF7C       # (path); an existing directory is ok
GET_ATTR = 0x4041F0CC    # (path, &attributes)
CAPACITY = 0x4041F49C    # (drive, &cluster bytes, &clusters, &free clusters)
CAPACITY_2 = 0x4041F568  # the same method entered through the second base class: this is 4 higher
# inner helpers: fill a 24-byte record (RECORD below)
STAT_PATH = 0x4041F1D0   # (path, record)
STAT_HANDLE = 0x4041F334  # (handle, record)
FIND_FIRST = 0x4041F6E4  # (record, "dir\pattern", search); search is the caller's 0xfc bytes, used here as a key
FIND_NEXT = 0x4041F644   # (record, search)
FIND_CLOSE = 0x4041FAF4  # (search)
MOUNT = 0x4041EB24       # (drive "C:"): the FAT library's mount, which would read the boot sector
# SdMemoryDriver (two objects, one per slot): its open (driver vtable +0xc, from `FileSystemService::MountVolume`)
# runs the card-init step table (CMD0, ACMD41, CSD...) unless byte +0x31, "initialized", is already set.
# Setting it on entry (+0x36 is the card kind: 1 SD, 2 MMC) skips the SD protocol; without a card the
# table times out for 2.3 s. A tap, not a stub: the function itself then returns 1.
SD_OPEN = 0x404DA208     # (driver)
UNSUPPORTED = {0x4041F004: "remove directory", 0x4041F080: "rename", 0x4041F14C: "set attributes",
               0x4041FD68: "set file time"}

MEDIA_SERVICE = 0x41002704  # MediaConnectionService*: +0xc drive table (24 bytes each, letter at +4), +0x18 drive count
# error codes of the FAT library, as FatFileSystemWrapper stores them (0x4041fe48 turns them into the public ones)
OK, BAD_HANDLE, NOT_FOUND, FAILED = 0, 2, 5, 4
MODES = {  # FileSystemService open mode -> host flags (the wrapper's own table is at 0x4041ebc0)
    0: os.O_WRONLY | os.O_CREAT,
    1: os.O_RDONLY,
    2: os.O_RDWR,
    3: os.O_RDWR | os.O_APPEND,
    4: os.O_WRONLY | os.O_TRUNC,
}
MODE_NAMES = {0: "create", 1: "read", 2: "read/write", 3: "append", 4: "truncate"}
ATTR_DIR, ATTR_FILE = 0x10, 0x20
RECORD = "<13sBHH2xI"  # name, attributes, date, time, size
FAT_DATE, FAT_TIME = (2017 - 1980) << 9 | 1 << 5 | 1, 0  # every file: 2017-01-01 00:00
RESOURCE_DRIVES = "ABE"
# shortcut: a fixed 1 GB volume, half free, for every drive. Use the real numbers when the card's free space matters.
CLUSTER_BYTES, CLUSTERS, FREE_CLUSTERS = 0x8000, 0x8000, 0x4000


class Files:
    def __init__(self, machine):
        self.m = machine
        self.tmp = tempfile.TemporaryDirectory(prefix="kpemu-files-")
        self.roots = {}     # drive letter -> host directory, or None
        self.copied = set()  # resource drives that already moved to the temporary directory
        self.open = {}      # handle -> (host fd, drive letter)
        self.finds = {}     # search address -> names still to report, with their directory

    # --- host side ----------------------------------------------------------------

    def root(self, letter, write=False):
        if letter not in self.roots:
            if letter in RESOURCE_DRIVES:
                found = self.m.root / "res" / letter
                self.roots[letter] = found if found.is_dir() else None
            elif letter == "C":
                card = self.m.board.get("sdcard")
                self.roots[letter] = Path(card) if card else Path(self.tmp.name) / letter
                self.roots[letter].mkdir(exist_ok=bool(card))
            else:
                self.roots[letter] = Path(self.tmp.name) / letter
                self.roots[letter].mkdir()
        if write and letter in RESOURCE_DRIVES and letter not in self.copied and self.roots[letter]:
            self.roots[letter] = Path(shutil.copytree(self.roots[letter], Path(self.tmp.name) / letter))
            self.copied.add(letter)
        return self.roots[letter]

    def host(self, path, write=False):
        r"""`E:\Dir\Name.bin` -> (drive letter, host path or None). The last part need not exist."""
        letter, parts = path[:1].upper(), [p for p in path[2:].replace("/", "\\").split("\\") if p not in ("", ".")]
        here = self.root(letter, write) if path[1:2] == ":" else None
        if here is None or ".." in parts:  # ..: a guest path must not leave its drive directory
            return letter, None
        for i, part in enumerate(parts):
            names = os.listdir(here) if here.is_dir() else []
            match = part if part in names else next((n for n in names if n.lower() == part.lower()), None)
            if match is None and i < len(parts) - 1:
                return letter, None
            here = here / (match or part)
        return letter, here

    # --- guest side ---------------------------------------------------------------

    def done(self, cpu, letter, error, this=None):
        """Store the error as the wrapper does: in this+8 and in its per-drive table. Returns the method's result."""
        m, this = self.m, cpu.arg(0) if this is None else this
        m.write(this + 8, struct.pack("<I", error))
        service = m.r32(MEDIA_SERVICE)
        table = m.r32(service + 0xC)
        for i in range(m.r32(service + 0x18)):
            if m.read(table + 24 * i + 4, 1) == letter.encode("latin-1"):
                m.write(m.r32(this + 0xC) + 4 * i, struct.pack("<I", error))
        return int(error == OK)

    def io(self, cpu, fn):
        """A method on an open file: run fn(host fd) for the handle in the second argument."""
        fd, letter = self.open.get(cpu.arg(1), (None, ""))
        if fd is None:
            return self.done(cpu, letter, BAD_HANDLE)
        try:
            fn(fd)
        except (OSError, IndexError):  # e.g. a write to a file opened for reading, an unknown seek origin
            return self.done(cpu, letter, FAILED)
        return self.done(cpu, letter, OK)

    def record(self, addr, path):
        info = path.stat()
        attr, size = (ATTR_DIR, 0) if path.is_dir() else (ATTR_FILE, info.st_size)
        self.m.write(addr, struct.pack(RECORD, path.name.encode("latin-1", "replace")[:12], attr, FAT_DATE, FAT_TIME, size))

    def op_open(self, cpu):
        m, mode, out = self.m, cpu.arg(2), cpu.arg(3)
        name = m.cstr(cpu.arg(1))
        m.write(out, b"\xff" * 4)
        letter, path = self.host(name, write=mode != 1)
        try:
            if path is None or mode not in MODES or path.is_dir():
                raise FileNotFoundError
            fd = os.open(path, MODES[mode], 0o644)
        except OSError:
            m.add_log(f"files: open {name} ({MODE_NAMES.get(mode, mode)}) failed: not found")
            return self.done(cpu, letter, NOT_FOUND)
        handle = next(i for i in range(len(self.open) + 1) if i not in self.open)
        self.open[handle] = fd, letter
        m.write(out, struct.pack("<I", handle))
        m.add_log(f"files: open {name} ({MODE_NAMES[mode]}) -> {handle}, {os.fstat(fd).st_size} bytes")
        return self.done(cpu, letter, OK)

    def op_close(self, cpu):
        return self.io(cpu, lambda fd: (os.close(fd), self.open.pop(cpu.arg(1))))

    def op_read(self, cpu):
        return self.io(cpu, lambda fd: self.m.write(cpu.arg(2), os.read(fd, cpu.arg(3))))

    def op_write(self, cpu):
        return self.io(cpu, lambda fd: os.write(fd, self.m.read(cpu.arg(2), cpu.arg(3))))

    def op_seek(self, cpu):
        offset = cpu.arg(2) - (cpu.arg(2) >> 31 << 32)  # signed
        return self.io(cpu, lambda fd: os.lseek(fd, offset, (os.SEEK_SET, os.SEEK_CUR, os.SEEK_END)[cpu.arg(3)]))

    def op_tell(self, cpu):
        self.m.write(cpu.arg(2), bytes(4))
        return self.io(cpu, lambda fd: self.m.write(cpu.arg(2), struct.pack("<I", os.lseek(fd, 0, os.SEEK_CUR))))

    def op_delete(self, cpu):
        name = self.m.cstr(cpu.arg(1))
        letter, path = self.host(name, write=True)
        if path is None or not path.is_file():
            return self.done(cpu, letter, NOT_FOUND)
        path.unlink()
        self.m.add_log(f"files: delete {name}")
        return self.done(cpu, letter, OK)

    def op_mkdir(self, cpu):
        name = self.m.cstr(cpu.arg(1))
        letter, path = self.host(name, write=True)
        if path is None or path.is_file():
            return self.done(cpu, letter, NOT_FOUND)
        if not path.is_dir():
            path.mkdir()
            self.m.add_log(f"files: mkdir {name}")
        return self.done(cpu, letter, OK)

    def op_get_attr(self, cpu):
        letter, path = self.host(self.m.cstr(cpu.arg(1)))
        if path is None or not path.exists():
            return self.done(cpu, letter, NOT_FOUND)
        self.m.write(cpu.arg(2), struct.pack("<I", ATTR_DIR if path.is_dir() else ATTR_FILE))
        return self.done(cpu, letter, OK)

    def op_capacity(self, cpu, this=None):
        letter = self.m.cstr(cpu.arg(1))[:1].upper()
        if self.root(letter) is None:
            return self.done(cpu, letter, NOT_FOUND, this)
        for addr, value in zip((cpu.arg(2), cpu.arg(3), cpu.arg(4)), (CLUSTER_BYTES, CLUSTERS, FREE_CLUSTERS)):
            self.m.write(addr, struct.pack("<I", value))
        return self.done(cpu, letter, OK, this)

    def op_stat_path(self, cpu):
        letter, path = self.host(self.m.cstr(cpu.arg(1)))
        if path is None or not path.exists():
            return self.done(cpu, letter, NOT_FOUND)
        self.record(cpu.arg(2), path)
        return self.done(cpu, letter, OK)

    def op_stat_handle(self, cpu):
        return self.io(cpu, lambda fd: self.m.write(cpu.arg(2), struct.pack(
            RECORD, b"", ATTR_FILE, FAT_DATE, FAT_TIME, os.fstat(fd).st_size)))

    def op_find_first(self, cpu):
        where, _, pattern = self.m.cstr(cpu.arg(2)).replace("/", "\\").rpartition("\\")
        letter, path = self.host(where + "\\")
        if path is None or not path.is_dir():
            return self.done(cpu, letter, NOT_FOUND)
        pattern = "*" if pattern == "*.*" else pattern.upper()
        # shortcut: names longer than 8.3 are left out (the record has 12 characters). Make short names if a card needs them.
        names = sorted(n for n in os.listdir(path) if len(n) <= 12 and fnmatch.fnmatchcase(n.upper(), pattern))
        self.finds[cpu.arg(3)] = letter, path, names
        return self.next_found(cpu, cpu.arg(3))

    def next_found(self, cpu, search):
        letter, path, names = self.finds.get(search, ("", None, []))
        if not names:
            return self.done(cpu, letter, NOT_FOUND)
        self.record(cpu.arg(1), path / names.pop(0))
        return self.done(cpu, letter, OK)

    def op_find_close(self, cpu):
        self.finds.pop(cpu.arg(1), None)
        return 1

    def op_mount(self, cpu):
        letter = self.m.cstr(cpu.arg(1))[:1].upper()
        return self.done(cpu, letter, OK if self.root(letter) else NOT_FOUND)

    def sd_open(self, cpu):
        self.m.write(cpu.arg(0) + 0x31, b"\1")
        self.m.write(cpu.arg(0) + 0x36, b"\1")

    def unsupported(self, what):
        def stub(cpu):
            self.m.add_log(f"files: {what} is not implemented ({self.m.cstr(cpu.arg(1))}): failed")
            return self.done(cpu, self.m.cstr(cpu.arg(1))[:1].upper(), FAILED)
        return stub


def install(machine):
    files, dc = Files(machine), machine.cpus[0]
    for addr, fn in ((OPEN, files.op_open), (CLOSE, files.op_close), (READ, files.op_read), (WRITE, files.op_write),
                     (SEEK, files.op_seek), (TELL, files.op_tell), (DELETE, files.op_delete), (MKDIR, files.op_mkdir),
                     (GET_ATTR, files.op_get_attr), (CAPACITY, files.op_capacity),
                     (CAPACITY_2, lambda cpu: files.op_capacity(cpu, cpu.arg(0) - 4)),
                     (STAT_PATH, files.op_stat_path), (STAT_HANDLE, files.op_stat_handle),
                     (FIND_FIRST, files.op_find_first), (FIND_NEXT, lambda cpu: files.next_found(cpu, cpu.arg(2))),
                     (FIND_CLOSE, files.op_find_close)):
        dc.stub(addr, fn)
    dc.tap(SD_OPEN, files.sd_open)
    for addr, what in UNSUPPORTED.items():
        dc.stub(addr, files.unsupported(what))
