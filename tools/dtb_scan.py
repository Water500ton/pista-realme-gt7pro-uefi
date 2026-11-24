#!/usr/bin/env python3
"""Scan an image for FDT blobs, print model/compatible, optionally extract.

Usage:
  dtb_scan.py <image> [--extract DIR] [--grep REGEX]

Handles: raw dtb, dtb partition (appended DTBs), Android DTBO v1/v2.
"""
import argparse
import os
import re
import struct
import sys


def fdt_info(blob):
    if len(blob) < 0x30 or blob[:4] != b"\xd0\x0d\xfe\xed":
        return None
    totalsize = struct.unpack_from(">I", blob, 4)[0]
    off_struct = struct.unpack_from(">I", blob, 8)[0]
    off_strings = struct.unpack_from(">I", blob, 12)[0]
    size_strings = struct.unpack_from(">I", blob, 32)[0]
    if off_struct >= len(blob) or off_strings >= len(blob):
        return None
    strings = blob[off_strings:off_strings + size_strings]
    pos = off_struct
    depth = 0
    model = None
    compat = []
    while pos + 4 <= len(blob):
        tok = struct.unpack_from(">I", blob, pos)[0]
        pos += 4
        if tok == 1:  # BEGIN_NODE
            end = blob.index(b"\x00", pos)
            pos = (end + 1 + 3) & ~3
            depth += 1
        elif tok == 2:  # END_NODE
            depth -= 1
            if depth < 0:
                break
        elif tok == 3:  # PROP
            ln, nameoff = struct.unpack_from(">II", blob, pos)
            pos += 8
            name_end = strings.index(b"\x00", nameoff)
            name = strings[nameoff:name_end].decode("ascii", "ignore")
            val = blob[pos:pos + ln]
            pos += (ln + 3) & ~3
            if depth <= 1:
                if name == "model":
                    model = val.rstrip(b"\x00").decode("utf-8", "ignore")
                elif name == "compatible":
                    compat = [s.decode("ascii", "ignore") for s in val.split(b"\x00") if s]
        elif tok == 4:  # NOP
            pass
        elif tok == 9:  # END
            break
        else:
            break
    return {"size": totalsize, "model": model, "compatible": compat}


def dtbo_entries(data):
    """Yield (index, offset, size) for Android DTBO v1/v2."""
    if len(data) < 32:
        return []
    magic, total, hdr, entry_size, entry_count, entry_offset, page, version = struct.unpack_from(">8I", data, 0)
    if magic != 0xD7B7AB1E:
        return []
    out = []
    for i in range(entry_count):
        off = entry_offset + i * entry_size
        if off + 16 > len(data):
            break
        dsize, doff = struct.unpack_from(">II", data, off)
        out.append((i, doff, dsize))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--extract", default=None)
    ap.add_argument("--grep", default=None, help="only report models matching regex")
    ap.add_argument("--all", action="store_true")
    args = ap.parse_args()

    data = open(args.image, "rb").read()
    found = []  # (offset, size, info)

    for m in re.finditer(b"\xd0\x0d\xfe\xed", data):
        off = m.start()
        info = fdt_info(data[off:off + 0x200000])
        if info and info["model"]:
            found.append((off, info["size"], info))

    entries = dtbo_entries(data)
    for idx, off, size in entries:
        info = fdt_info(data[off:off + size])
        if info:
            found.append((off, size, dict(info, dtbo_index=idx)))

    pat = re.compile(args.grep, re.I) if args.grep else None
    seen = set()
    for off, size, info in sorted(found, key=lambda x: x[0]):
        key = (off, info.get("model"))
        if key in seen:
            continue
        seen.add(key)
        text = " ".join([info.get("model") or ""] + info.get("compatible", []))
        if pat and not pat.search(text) and not args.all:
            continue
        print(f"0x{off:08x} size=0x{size:08x} model={info.get('model')!r} "
              f"compat={','.join(info.get('compatible', [])[:4])}")
        if args.extract:
            os.makedirs(args.extract, exist_ok=True)
            name = re.sub(r"[^A-Za-z0-9_.-]+", "_", info.get("model") or f"dtb_{off:x}")
            path = os.path.join(args.extract, f"{name}.dtb")
            open(path, "wb").write(data[off:off + size])
            print(f"  -> {path}")

    if not found:
        print("no FDT found", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
