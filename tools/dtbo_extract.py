#!/usr/bin/env python3
"""Extract DTBO partition entries (Android dt_table) to files.

Usage: dtbo_extract.py dtbo.img OUTDIR
"""
import os
import struct
import sys


def main():
    img, outdir = sys.argv[1], sys.argv[2]
    data = open(img, "rb").read()
    magic, total, hdr, esize, ecount, eoff, page, ver = struct.unpack_from(">8I", data, 0)
    if magic != 0xD7B7AB1E:
        print("not a DTBO image", file=sys.stderr)
        return 1
    os.makedirs(outdir, exist_ok=True)
    for i in range(ecount):
        off = eoff + i * esize
        dsize, doff, did, rev = struct.unpack_from(">4I", data, off)
        blob = data[doff:doff + dsize]
        if blob[:4] != b"\xd0\x0d\xfe\xed":
            print(f"entry {i}: bad magic at 0x{doff:x}", file=sys.stderr)
            continue
        path = os.path.join(outdir, f"ovl_{i}.dtb")
        open(path, "wb").write(blob)
        print(f"entry {i}: off=0x{doff:x} size=0x{dsize:x} id={did} -> {path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
