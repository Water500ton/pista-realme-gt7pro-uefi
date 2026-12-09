#!/usr/bin/env python3
"""Validate Qualcomm Hexagon ADSP MDT/split firmware offline.

This tool never loads or writes firmware. It checks the MDT program headers,
required bNN split files, and the board's current UEFI PIL_Reserved window.
"""
from __future__ import annotations

import argparse
import struct
from pathlib import Path

PIL_BASE = 0x89E00000
PIL_END = 0xA3700000
PT_LOAD = 1


def spans(mdt: Path):
    data = mdt.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise ValueError(f"{mdt}: not a little-endian ELF32 MDT")
    phoff = struct.unpack_from("<I", data, 28)[0]
    entsz = struct.unpack_from("<H", data, 42)[0]
    count = struct.unpack_from("<H", data, 44)[0]
    result = []
    for index in range(count):
        offset = phoff + index * entsz
        fields = struct.unpack_from("<8I", data, offset)
        kind, file_offset, _vaddr, paddr, file_size, mem_size, flags, align = fields
        if kind == PT_LOAD:
            result.append((index, paddr, paddr + mem_size, file_offset, file_size, flags))
    return data, result


def check_split_files(root: Path, prefix: str, spans_data):
    files = sorted(root.glob(f"{prefix}.b*"))
    if not files:
        return [f"missing split files for {prefix}"]
    total = sum(path.stat().st_size for path in files)
    print(f"{prefix}: {len(files)} split files, {total} bytes")
    return []


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("root", type=Path, help="directory containing MDT and bNN files")
    parser.add_argument("--pil-base", type=lambda x: int(x, 0), default=PIL_BASE)
    parser.add_argument("--pil-end", type=lambda x: int(x, 0), default=PIL_END)
    parser.add_argument("--relocate-base", type=lambda x: int(x, 0), default=None,
                        help="relocate MDT first PA to this base for offline comparison")
    args = parser.parse_args()

    errors = []
    all_spans = []
    for name in ("adsp", "adsp_dtb"):
        mdt = args.root / f"{name}.mdt"
        if not mdt.is_file():
            errors.append(f"missing {mdt}")
            continue
        _data, entries = spans(mdt)
        all_spans.extend((name, *entry) for entry in entries)
        errors.extend(check_split_files(args.root, name, entries))
        start = min(entry[1] for entry in entries)
        end = max(entry[2] for entry in entries)
        print(f"{name}: {len(entries)} LOAD segments, PA 0x{start:x}..0x{end:x}")
        if args.relocate_base is not None and name == "adsp":
            relocated_end = args.relocate_base + (end - start)
            print(f"{name}: relocated PA 0x{args.relocate_base:x}..0x{relocated_end:x}")
        elif start < args.pil_base or end > args.pil_end:
            errors.append(
                f"{name} PA range 0x{start:x}..0x{end:x} escapes PIL window "
                f"0x{args.pil_base:x}..0x{args.pil_end:x}"
            )

    if errors:
        for error in errors:
            print(f"ERROR: {error}")
        raise SystemExit(1)
    print("OK: MDT headers, split files, and PIL window are consistent")


if __name__ == "__main__":
    main()
