"""NAND flash: the controller library below `CNandFlashDriver`, minus sector I/O (flash.py). The raw read goes to the flash model of devices/nandc.py.

Every `CNandFlashDriver` method takes the driver mutex and calls one function of a C library
at 0x4062c000..0x4062f000 (controller 0x32800000, flash translation layer with its tables at
0x30000000). Only the driver calls that library, so stubbing its entry points replaces the
hardware and leaves the driver class itself (state, mutex, partition table) to the firmware.
With these stubs power-up and `FileSystemService::MountVolume` succeed for B, E and A.
"""
import struct

GET_INFO = 0x4062DB40   # (out): geometry, copied to driver+0x40
GET_MODE = 0x4062DD38   # (out): controller register 0x230
# Copied to driver+0x40: blocks, pages per block, 512-byte sectors per page, bytes per page (inferred);
# then a flag byte. `SaveNandFsImage` reads +0x48 as sectors per page (block = +0x44 * +0x48 sectors).
# 128 MB covers the partition table `NandFlashDriver::IsValidPartition` expects.
GEOMETRY = struct.pack("<4IB", 1024, 64, 4, 2048, 0)
SUCCEED = {  # return 0 and do nothing
    0x4062D0C8: "init(work memory 0x30000000)",
    0x4062D2D0: "reset",
    0x4062DCD0: "set mode",
    0x4062DDA0: "set mode 2",
    0x4062D128: "erase",
    0x4062D710: "write raw pages (block, page, count, buf): dropped",
    0x4062ECA0: "partition table: prepare",
    0x4062EB54: "partition table: read (buf)",  # shortcut: buffer left as is, so IsValidPartition (no caller found) fails; build an MBR if a caller appears
    0x4062EC18: "unknown", 0x4062ED7C: "unknown", 0x4062EE6C: "unknown", 0x4062DE10: "unknown",
}
READ_RAW = 0x4062D5F8   # (block, page, count, buf): pages outside the translation layer


def read_raw(cpu):
    """The raw flash model (devices/nandc.py); erased until something is written to it."""
    cpu.machine.write(cpu.arg(3), cpu.machine.flash.read(cpu.arg(0), cpu.arg(1), cpu.arg(2)))
    return 0


def install(machine):
    dc = machine.cpus[0]
    for addr in SUCCEED:
        dc.stub(addr)
    dc.stub(GET_INFO, lambda cpu: machine.write(cpu.arg(0), GEOMETRY))
    dc.stub(GET_MODE, lambda cpu: machine.write(cpu.arg(0), bytes(4)) or 0)
    dc.stub(READ_RAW, read_raw)
