#!/usr/bin/env python3
"""Extract PE32 drivers / payloads from a Qualcomm `uefi.img` (UEFI FD).

The image is an ELF wrapping one or more EFI firmware volumes (FV). Driver
volumes are usually LZMA-compressed inside a GUIDed section, so the extractor
walks FFS -> sections, decompresses nested FVs and emits:

  <out>/Binaries/<device>/QcomPkg/Drivers/<Name>/<Name>.efi
                                                <Name>.depex   (if present)
                                                <Name>.inf     (binary INF)
  <out>/rawfiles/<Name>          (panel XML, cfg, BMP, ...)
  <out>/inventory.tsv

Usage: uefi_img_extract.py uefi.img OUTDIR [--device pista]
"""
import argparse
import hashlib
import os
import re
import struct
import sys
import lzma

LZMA_GUID = bytes.fromhex("98584eee143959429d6edc7bd79403cf")
FFS2_GUID = bytes.fromhex("78e58c8c3d8a1c4f9935896185c32dd3")
FFS3_GUID = bytes.fromhex("7ac07354cb3dca4dbd6f1e9689e7349a")

FILE_TYPE = {0x01: "RAW", 0x02: "FREEFORM", 0x03: "SEC", 0x04: "PEI_CORE",
             0x05: "DXE_CORE", 0x06: "PEIM", 0x07: "DRIVER", 0x09: "APPLICATION",
             0x0B: "FV_IMAGE", 0x0F: "MM_STANDALONE"}
SEC_TYPE = {0x02: "GUID_DEFINED", 0x10: "PE32", 0x11: "PIC", 0x12: "TE",
            0x13: "DXE_DEPEX", 0x15: "UI", 0x17: "FV_IMAGE", 0x19: "RAW"}


def guid_str(b):
    return "%08X-%04X-%04X-%s-%s" % (
        struct.unpack("<I", b[0:4])[0], struct.unpack("<H", b[4:6])[0],
        struct.unpack("<H", b[6:8])[0], b[8:10].hex().upper(), b[10:16].hex().upper())


def safe(name):
    return re.sub(r"[^A-Za-z0-9_.+-]+", "_", name).strip("_")[:64]


def lzma_decompress(payload):
    """EDK2 LZMA GUIDed-section payload: 5-byte props + 8-byte size + stream."""
    if len(payload) < 13:
        raise ValueError("short LZMA payload")
    props = payload[0]
    dict_size = struct.unpack_from("<I", payload, 1)[0]
    usize = struct.unpack_from("<Q", payload, 5)[0]
    lc, lp, pb = props % 9, (props // 9) % 5, props // 45
    dec = lzma.LZMADecompressor(
        format=lzma.FORMAT_RAW,
        filters=[{"id": lzma.FILTER_LZMA1, "dict_size": dict_size,
                  "lc": lc, "lp": lp, "pb": pb}])
    out = dec.decompress(payload[13:], max_length=usize)
    if len(out) != usize:
        # feed in chunks; some streams need more input than one call
        chunks = [out]
        got = len(out)
        data = payload[13:]
        while got < usize and not dec.eof:
            piece = dec.decompress(data, max_length=usize - got)
            if not piece:
                break
            chunks.append(piece)
            got += len(piece)
        out = b"".join(chunks)
    return out


def iter_sections(stream):
    pos = 0
    while pos + 4 <= len(stream):
        size = stream[pos] | (stream[pos + 1] << 8) | (stream[pos + 2] << 16)
        stype = stream[pos + 3]
        if size < 4 or pos + size > len(stream):
            return
        yield stype, pos, size, stream[pos + 4:pos + size]
        pos += (size + 3) & ~3


def parse_ffs(fv, start, end):
    off = start
    while off + 24 <= end:
        name = fv[off:off + 16]
        if name == b"\xff" * 16:
            size = fv[off + 0x14] | (fv[off + 0x15] << 8) | (fv[off + 0x16] << 16)
            if 24 <= size <= end - off:
                off += (size + 7) & ~7
            else:
                off += 8
            continue
        ftype = fv[off + 0x12]
        size = fv[off + 0x14] | (fv[off + 0x15] << 8) | (fv[off + 0x16] << 16)
        if size < 24 or off + size > end:
            return
        yield off, name, ftype, fv[off + 24:off + size]
        off += (size + 7) & ~7


def find_fv_offsets(data):
    """Return offsets of plausible FV headers (ELF section data included)."""
    out = []
    for m in re.finditer(b"_FVH", data):
        base = m.start() - 0x28
        if base < 0 or base + 0x48 > len(data):
            continue
        fs_guid = data[base + 0x10:base + 0x20]
        if fs_guid not in (FFS2_GUID, FFS3_GUID):
            continue
        fvlen = struct.unpack_from("<Q", data, base + 0x20)[0]
        hdrlen = struct.unpack_from("<H", data, base + 0x30)[0]
        if not (0x38 <= hdrlen <= 0x200) or fvlen < 0x100 or fvlen > len(data) - base:
            continue
        out.append((base, fvlen, hdrlen))
    return out


class Collector:
    def __init__(self, outdir, device):
        self.outdir = outdir
        self.device = device
        self.drivers = {}   # name -> {"pe32":..., "depex":..., "guid":..., "fv":...}
        self.payloads = {}  # name -> bytes
        self.seen_fv = set()
        self.used_guids = set()

    def add_payload(self, name, data):
        if name and name not in self.payloads:
            self.payloads[name] = data

    def add_driver(self, name, guid, pe32, depex):
        import uuid
        if not name:
            name = "Driver_" + (guid.split("-")[0] if guid else hashlib.sha1(pe32).hexdigest()[:8])
        if name in self.drivers:
            return
        if not guid or guid.upper() == "00000000-0000-0000-0000-000000000000" or guid in self.used_guids:
            guid = str(uuid.uuid5(uuid.NAMESPACE_URL, f"{self.device}/{name}")).upper()
        self.used_guids.add(guid)
        self.drivers[name] = {"pe32": pe32, "depex": depex, "guid": guid}

    def walk_stream(self, stream, fname=None, depex=None, depth=0, ffs_guid=""):
        if depth > 6:
            return
        secs = list(iter_sections(stream))
        ui = fname
        for stype, pos, size, payload in secs:
            if stype == 0x15:
                try:
                    ui = payload.decode("utf-16le").split("\x00")[0].strip()
                except UnicodeDecodeError:
                    pass
            elif stype == 0x13:
                depex = payload
        for stype, pos, size, payload in secs:
            if stype in (0x10, 0x12):
                self.add_driver(ui, ffs_guid, payload, depex)
            elif stype == 0x02:  # GUIDed section
                guid = payload[0:16]
                doff, attrs = struct.unpack_from("<HH", payload, 16)
                body = payload[max(doff - 4, 0):]
                if guid == LZMA_GUID and (attrs & 1):
                    try:
                        body = lzma_decompress(body)
                    except Exception as exc:
                        print(f"  ! LZMA decompress failed ({exc})", file=sys.stderr)
                        continue
                self.walk_stream(body, ui, depex, depth + 1, ffs_guid)
            elif stype == 0x17:  # nested FV
                self.walk_fv(payload, depth + 1)
            elif stype == 0x01:  # compression section
                ctype = payload[4] if len(payload) > 4 else 0
                if ctype == 0:
                    self.walk_stream(payload[5:], ui, depex, depth + 1, ffs_guid)
                else:
                    self.add_payload((ui or "payload") + f".comp{ctype}", payload)
            else:
                if ui and stype in (0x19, 0x14, 0x18):
                    self.add_payload(ui, payload)
                elif stype in (0x19, 0x14) and payload:
                    tag = hashlib.sha1(payload).hexdigest()[:10]
                    self.add_payload(f"unnamed_{tag}", payload)

    def walk_fv(self, data, depth=0):
        for base, fvlen, hdrlen in find_fv_offsets(data):
            key = (base, fvlen)
            if key in self.seen_fv:
                continue
            self.seen_fv.add(key)
            fv = data[base:base + fvlen]
            for off, name, ftype, body in parse_ffs(fv, hdrlen, fvlen):
                self.walk_stream(body, None, None, depth, guid_str(name))

    def walk_elf(self, data):
        if data[:4] != b"\x7fELF":
            self.walk_fv(data)
            return
        phoff = struct.unpack_from("<Q", data, 0x20)[0]
        phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
        for i in range(phnum):
            off = phoff + i * phentsize
            p_type = struct.unpack_from("<I", data, off)[0]
            p_offset = struct.unpack_from("<Q", data, off + 8)[0]
            p_filesz = struct.unpack_from("<Q", data, off + 0x20)[0]
            if p_type == 1 and p_filesz:
                self.walk_fv(data[p_offset:p_offset + p_filesz])

    def emit(self):
        root = os.path.join(self.outdir, "Binaries", self.device)
        rawdir = os.path.join(self.outdir, "rawfiles")
        os.makedirs(root, exist_ok=True)
        os.makedirs(rawdir, exist_ok=True)
        rows = []
        for name, d in sorted(self.drivers.items()):
            dname = safe(name)
            folder = os.path.join(root, "QcomPkg", "Drivers", dname)
            os.makedirs(folder, exist_ok=True)
            efi_name = dname + ".efi"
            open(os.path.join(folder, efi_name), "wb").write(d["pe32"])
            depex_ref = ""
            if d.get("depex"):
                open(os.path.join(folder, dname + ".depex"), "wb").write(d["depex"])
                depex_ref = f"  DXE_DEPEX|{dname}.depex|*\n"
            modtype = "DXE_DRIVER"
            if re.search(r"DxeCore", name):
                modtype = "DXE_CORE"
            elif re.search(r"Runtime|Variable", name):
                modtype = "DXE_RUNTIME_DRIVER"
            elif re.search(r"^Ebl$|QcomChargerApp", name):
                modtype = "UEFI_APPLICATION"
            guid = d.get("guid") or "00000000-0000-0000-0000-000000000000"
            depex_section = "" if modtype in ("APPLICATION", "UEFI_APPLICATION") else "\n[Depex]\n  TRUE\n"
            inf = f"""[Defines]
  INF_VERSION                    = 0x0001001B
  BASE_NAME                      = {dname}
  FILE_GUID                      = {guid}
  MODULE_TYPE                    = {modtype}
  VERSION_STRING                 = 1.0
  ENTRY_POINT                    = EfiEntry

[Binaries.AARCH64]
{depex_ref}  PE32|{efi_name}|*
{depex_section}"""
            open(os.path.join(folder, dname + ".inf"), "w").write(inf)
            rows.append((dname, len(d["pe32"]), bool(d.get("depex")), "Binaries/%s/QcomPkg/Drivers/%s/%s.inf" % (self.device, dname, dname)))
        for name, blob in sorted(self.payloads.items()):
            if not name:
                continue
            p = os.path.join(rawdir, safe(name))
            open(p, "wb").write(blob)
        with open(os.path.join(self.outdir, "inventory.tsv"), "w") as fh:
            fh.write("name\tefi_size\tdepex\tinf_path\n")
            for r in rows:
                fh.write(f"{r[0]}\t{r[1]}\t{int(r[2])}\t{r[3]}\n")
        return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("outdir")
    ap.add_argument("--device", default="pista")
    args = ap.parse_args()
    data = open(args.image, "rb").read()
    col = Collector(args.outdir, args.device)
    col.walk_elf(data)
    rows = col.emit()
    print(f"drivers: {len(rows)}  payloads: {len(col.payloads)}  -> {args.outdir}")
    for r in rows:
        print(f"  {r[0]:36s} {r[1]:9d} depex={int(r[2])}")


if __name__ == "__main__":
    main()
