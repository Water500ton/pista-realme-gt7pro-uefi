#!/usr/bin/env python3
"""Create a minimal FAT16 image with an EFI/BOOT/BOOTAA64.EFI.

Usage: mkfat.py OUT.img SHELL.efi [--size MB] [--nsh TEXT]

Used to build a ready-to-dd ESP for pista UEFI testing:
  dd if=dist/esp/esp.img of=/dev/sdX bs=4M
"""
import math
import struct
import sys

SECTOR = 512
SPC = 8          # 4 KiB clusters
RESERVED = 1
NUM_FATS = 2
ROOT_ENTRIES = 512


def fat16_layout(total_sectors):
    root_sectors = (ROOT_ENTRIES * 32 + SECTOR - 1) // SECTOR
    fat_sectors = 1
    while True:
        clusters = (total_sectors - RESERVED - root_sectors - NUM_FATS * fat_sectors) // SPC
        need = math.ceil((clusters + 2) * 2 / SECTOR)
        if need <= fat_sectors:
            return clusters, fat_sectors, root_sectors
        fat_sectors = need


def dirent(name, ext, attr, cluster, size):
    e = bytearray(32)
    e[0:8] = name.ljust(8)[:8].encode()
    e[8:11] = ext.ljust(3)[:3].encode()
    e[11] = attr
    struct.pack_into("<H", e, 26, cluster)
    struct.pack_into("<I", e, 28, size)
    return bytes(e)


def main():
    out, shell = sys.argv[1], sys.argv[2]
    total_mb = 64
    if "--size" in sys.argv:
        total_mb = int(sys.argv[sys.argv.index("--size") + 1])
    total_sectors = total_mb * 1024 * 1024 // SECTOR
    clusters, fat_sectors, root_sectors = fat16_layout(total_sectors)
    data_start = RESERVED + NUM_FATS * fat_sectors + root_sectors

    img = bytearray(total_sectors * SECTOR)
    bs = bytearray(512)
    bs[0:3] = b"\xEB\x3C\x90"
    bs[3:11] = b"MSWIN4.1"
    struct.pack_into("<H", bs, 11, SECTOR)
    bs[13] = SPC
    struct.pack_into("<H", bs, 14, RESERVED)
    bs[16] = NUM_FATS
    struct.pack_into("<H", bs, 17, ROOT_ENTRIES)
    struct.pack_into("<H", bs, 19, total_sectors if total_sectors < 0x10000 else 0)
    bs[21] = 0xF8
    struct.pack_into("<H", bs, 22, fat_sectors)
    struct.pack_into("<H", bs, 24, 32)   # sectors per track
    struct.pack_into("<H", bs, 26, 64)   # heads
    struct.pack_into("<I", bs, 28, 0)
    struct.pack_into("<I", bs, 32, total_sectors if total_sectors >= 0x10000 else 0)
    struct.pack_into("<I", bs, 36, 0x80)
    bs[38] = 0x29
    struct.pack_into("<I", bs, 39, 0x12345678)
    bs[43:54] = b"PISTA ESP  "
    bs[54:62] = b"FAT16   "
    bs[62:64] = b"\x55\xAA"
    img[0:512] = bs

    fat = bytearray(fat_sectors * SECTOR)
    struct.pack_into("<H", fat, 0, 0xFFF8)
    struct.pack_into("<H", fat, 2, 0xFFFF)

    # cluster allocation
    root_start = RESERVED + NUM_FATS * fat_sectors
    root_dir = bytearray(root_sectors * SECTOR)
    efi_cluster = 2
    boot_cluster = 3
    next_free = 4

    def alloc(size):
        nonlocal next_free
        n = max(1, math.ceil(size / (SPC * SECTOR)))
        start = next_free
        for i in range(n):
            struct.pack_into("<H", fat, (start + i) * 2,
                             (start + i + 1) if i < n - 1 else 0xFFFF)
        next_free += n
        return start

    shell_data = open(shell, "rb").read()
    nsh = ("echo PISTA UEFI SHELL OK\r\n"
           "map -r\r\n"
           "fs0:\r\n"
           "ls\r\n"
           "pause\r\n").encode()
    f_shell = alloc(len(shell_data))
    f_nsh = alloc(len(nsh))

    def write_cluster(c, data):
        off = (data_start + (c - 2) * SPC) * SECTOR
        img[off:off + len(data)] = data

    write_cluster(efi_cluster, dirent(".", "", 0x10, efi_cluster, 0) +
                  dirent("..", "", 0x10, 0, 0) +
                  dirent("BOOT", "", 0x10, boot_cluster, 0))
    write_cluster(boot_cluster, dirent(".", "", 0x10, boot_cluster, 0) +
                  dirent("..", "", 0x10, efi_cluster, 0) +
                  dirent("BOOTAA64", "EFI", 0x20, f_shell, len(shell_data)) +
                  dirent("STARTUP", "NSH", 0x20, f_nsh, len(nsh)))
    write_cluster(f_shell, shell_data)
    write_cluster(f_nsh, nsh)

    # root directory: volume label + EFI
    entry = bytearray(32)
    entry[0:11] = b"PISTA ESP  "
    entry[11] = 0x08
    root_dir[0:32] = entry
    root_dir[32:64] = dirent("EFI", "", 0x10, efi_cluster, 0)
    img[root_start * SECTOR:(root_start + root_sectors) * SECTOR] = root_dir

    # FAT copies
    for i in range(NUM_FATS):
        off = (RESERVED + i * fat_sectors) * SECTOR
        img[off:off + len(fat)] = fat

    open(out, "wb").write(img)
    print(f"{out}: {len(img)} B, clusters={clusters}, "
          f"shell={len(shell_data)} B, FAT16")


if __name__ == "__main__":
    main()
