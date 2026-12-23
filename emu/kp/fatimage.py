"""A FAT32 card image built from the files in a host directory (for the SD host model, `devices/sdhci.py`).

Layout as `mkfs.fat -F 32 -s 1` makes it behind an MBR: partition at LBA 2048, 32 reserved sectors, two
FATs, one sector per cluster, root directory from cluster 2 on (16 files per cluster). Only the **root directory** is
built: files with 8.3 names (upper-cased), no subdirectories. That is all the SD Writer reads.
shortcut: no long names or directories; go through mkfs.fat and mcopy if a test ever needs them.
"""
import struct
from pathlib import Path

SECTOR, START, RESERVED, MIN_CLUSTERS = 512, 2048, 32, 65525  # FAT32 needs at least 65525 clusters
ENTRIES = SECTOR // 32


def build(directory) -> bytes:
    files = []
    for path in sorted(Path(directory).iterdir()):
        base, dot, ext = path.name.upper().partition(".")
        if path.is_file() and len(base) <= 8 and len(ext) <= 3 and "." not in ext:
            files.append((f"{base:8}{ext:3}".encode("latin-1"), path.read_bytes()))
    root_clusters = max(1, -(-len(files) // ENTRIES))
    need = root_clusters + sum(-(-len(data) // SECTOR) for _, data in files)
    clusters = max(MIN_CLUSTERS, need)
    fat_sectors = -(-(clusters + 2) * 4 // SECTOR)
    data_start = START + RESERVED + 2 * fat_sectors
    total = data_start + clusters
    img = bytearray(total * SECTOR)
    img[0x1BE:0x1CE] = struct.pack("<B3xB3xII", 0, 0x0C, START, total - START)
    img[0x1FE:0x200] = b"\x55\xaa"
    boot = struct.pack("<3s8sHBHBHHBHHHIIIHHIHH12xBBBI11s8s", b"\xeb\x58\x90", b"MSWIN4.1", SECTOR, 1, RESERVED, 2, 0, 0, 0xF8, 0, 63, 255,
                       START, total - START, fat_sectors, 0, 0, 2, 1, 6, 0x80, 0, 0x29, 0, b"NO NAME    ", b"FAT32   ")
    boot = boot.ljust(SECTOR, b"\0")[:510] + b"\x55\xaa"
    img[START * SECTOR:(START + 1) * SECTOR] = boot
    fat = [0x0FFFFFF8, 0x0FFFFFFF]  # media entry, reserved

    def chain(count):  # the next `count` clusters, one after the other
        fat.extend([len(fat) + i + 1 for i in range(count - 1)] + [0x0FFFFFFF] * bool(count))

    chain(root_clusters)
    root = bytearray()
    for name, data in files:
        first, count = len(fat), -(-len(data) // SECTOR)
        chain(count)
        at = (data_start + first - 2) * SECTOR
        img[at:at + len(data)] = data
        first = first if count else 0
        root += struct.pack("<11sBBBHHHHHHHI", name, 0x20, 0, 0, 0, 0, 0, first >> 16, 0, 0, first & 0xFFFF, len(data))
    at = START * SECTOR + RESERVED * SECTOR
    for copy in range(2):
        start = at + copy * fat_sectors * SECTOR
        img[start:start + len(fat) * 4] = struct.pack(f"<{len(fat)}I", *fat)
    img[data_start * SECTOR:data_start * SECTOR + len(root)] = root
    return bytes(img)
