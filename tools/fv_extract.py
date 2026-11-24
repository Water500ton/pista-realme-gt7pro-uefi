#!/usr/bin/env python3
"""Extract EDK2 FV / FFS / sections from a raw firmware volume.

Usage: fv_extract.py <fv.bin> <outdir>

Outputs:
  <outdir>/ffs/<UI-or-guid>.efi     PE32/TE images
  <outdir>/payload/<UI-or-guid>     RAW / UI / cfg / xml payloads
  <outdir>/inventory.txt            one line per FFS file
"""
import os
import re
import struct
import sys

FFS2_GUID = bytes.fromhex("78e58c8c3d8a1c4f9935896185c32dd3")
LZMA_GUID = bytes.fromhex("98584eee143959429d6edc7bd79403cf")

SEC = {
    0x01: "COMPRESSION", 0x02: "GUID_DEFINED", 0x03: "DISPOSABLE",
    0x10: "PE32", 0x11: "PIC", 0x12: "TE", 0x13: "DXE_DEPEX",
    0x14: "VERSION", 0x15: "UI", 0x16: "COMPAT16", 0x17: "FV_IMAGE",
    0x18: "FREEFORM_SUBTYPE_GUID", 0x19: "RAW",
}
FILE_TYPE = {1: "RAW", 2: "FREEFORM", 3: "SEC", 4: "PEI_CORE", 5: "DXE_CORE",
             6: "PEIM", 7: "DRIVER", 8: "COMBINED_PEIM_DRIVER", 9: "APPLICATION",
             0x0A: "SMM", 0x0B: "FV_IMAGE", 0x0C: "COMBINED_SMM_DXE",
             0x0D: "SMM_CORE", 0x0F: "MM_STANDALONE"}


def guid_str(b):
    return "%08x-%04x-%04x-%s-%s" % (
        struct.unpack("<I", b[0:4])[0], struct.unpack("<H", b[4:6])[0],
        struct.unpack("<H", b[6:8])[0], b[8:10].hex(), b[10:16].hex())


def safe(name):
    return re.sub(r"[^A-Za-z0-9_.+-]+", "_", name)[:80]


def sections(data, base=0):
    """Yield (type, offset, size, payload) for each section in a stream."""
    pos = 0
    while pos + 4 <= len(data):
        size = data[pos] | (data[pos + 1] << 8) | (data[pos + 2] << 16)
        stype = data[pos + 3]
        if size < 4 or pos + size > len(data):
            return
        yield stype, base + pos, size, data[pos + 4:pos + size]
        pos += (size + 3) & ~3


def walk_sections(data, out, fname, depth=0):
    for stype, off, size, payload in sections(data):
        label = SEC.get(stype, f"0x{stype:02x}")
        if stype == 0x15:  # UI
            try:
                name = payload.decode("utf-16le").split("\x00")[0]
            except UnicodeDecodeError:
                name = None
            if name:
                fname = name
        elif stype in (0x10, 0x12):  # PE32 / TE
            ext = "efi" if stype == 0x10 else "te"
            path = os.path.join(out, "ffs", f"{safe(fname)}.{ext}")
            open(path, "wb").write(payload)
            yield fname, label, size, path
        elif stype == 0x17:  # nested FV
            sub = os.path.join(out, "payload", safe(fname) + ".fv")
            open(sub, "wb").write(payload)
            yield fname, label, size, sub
            yield from extract_fv(payload, out, depth + 1)
        elif stype in (0x02, 0x01):  # GUID defined / compression
            if stype == 0x01:
                inner = payload[5:]
            else:
                dguid = payload[0:16]
                doff = struct.unpack_from("<H", payload, 16)[0]
                attrs = struct.unpack_from("<H", payload, 18)[0]
                inner = payload[doff:]
                if attrs & 1 and dguid == LZMA_GUID:
                    attrs = 0  # already decompressed by caller
            yield from walk_sections(inner, out, fname, depth + 1)
        else:
            if fname and stype in (0x19, 0x14, 0x18):
                path = os.path.join(out, "payload", safe(fname))
                open(path, "wb").write(payload)
                yield fname, label, size, path


def extract_fv(fv, out, depth=0):
    pad = "  " * depth
    if len(fv) < 0x38:
        return
    if fv[0x28:0x2C] == b"_FVH":
        fvlen = min(struct.unpack_from("<Q", fv, 0x20)[0], len(fv))
        off = struct.unpack_from("<H", fv, 0x30)[0]
    else:
        # bare FFS stream (FV header stripped by the container)
        fvlen = len(fv)
        off = 0
    while off + 24 <= fvlen:
        name = fv[off:off + 16]
        if name == b"\xff" * 16:
            # erased gap / FFS free-space file
            psize = fv[off + 0x14] | (fv[off + 0x15] << 8) | (fv[off + 0x16] << 16)
            if psize >= 24 and off + psize <= fvlen and fv[off + 0x12] in (0xF0, 0xFF):
                off += (psize + 7) & ~7
            else:
                off += 8
            continue
        ftype = fv[off + 0x12]
        size = fv[off + 0x14] | (fv[off + 0x15] << 8) | (fv[off + 0x16] << 16)
        state = fv[off + 0x17]
        if size < 24 or off + size > fvlen:
            break
        body = fv[off + 24:off + size]
        fname = guid_str(name)
        label = FILE_TYPE.get(ftype, f"type{ftype}")
        if ftype not in (0xF0,):
            for item in walk_sections(body, out, fname, depth):
                yield (guid_str(name), label, size, state) + item[0:1] + item[1:]
        off += (size + 7) & ~7


def main():
    src, outdir = sys.argv[1], sys.argv[2]
    data = open(src, "rb").read()
    os.makedirs(os.path.join(outdir, "ffs"), exist_ok=True)
    os.makedirs(os.path.join(outdir, "payload"), exist_ok=True)
    rows = []
    for row in extract_fv(data, outdir):
        rows.append(row)
    with open(os.path.join(outdir, "inventory.txt"), "w") as fh:
        fh.write("# guid type ffs_size state ui_name section section_size path\n")
        for r in rows:
            guid, ftype, fsize, state = r[0], r[1], r[2], r[3]
            ui, sect, ssize, path = r[4], r[5], r[6], r[7]
            fh.write(f"{guid} {ftype:10s} {fsize:8d} 0x{state:02x} {ui:40s} {sect:10s} {ssize:8d} {path}\n")
            print(f"{ftype:10s} {ui:40s} {sect:10s} {ssize:8d} {path}")
    print(f"\n{len(rows)} sections extracted")


if __name__ == "__main__":
    main()
