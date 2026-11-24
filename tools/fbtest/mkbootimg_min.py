#!/usr/bin/env python3
"""Pack a minimal Android boot v4 image around a raw arm64 kernel blob.

Usage: mkbootimg_min.py KERNEL OUT
"""
import struct
import sys

PAGE = 4096
HDR_SIZE = 1584


def main():
    kernel, out = sys.argv[1], sys.argv[2]
    k = open(kernel, "rb").read()
    hdr = bytearray(HDR_SIZE)
    struct.pack_into("<8sIIII", hdr, 0, b"ANDROID!", len(k), 0, 0, HDR_SIZE)
    struct.pack_into("<4I", hdr, 24, 0, 0, 0, 0)
    struct.pack_into("<I", hdr, 40, 4)  # header_version
    img = bytes(hdr) + b"\x00" * (PAGE - HDR_SIZE) + k
    img += b"\x00" * ((PAGE - len(img) % PAGE) % PAGE)
    open(out, "wb").write(img)
    print(f"{out}: {len(img)} B, kernel {len(k)} B")


if __name__ == "__main__":
    main()
