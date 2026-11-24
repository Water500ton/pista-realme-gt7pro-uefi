#!/usr/bin/env python3
"""从一张能启动的旧镜像里反推出它用的驱动集合。

用途：m37 是唯一验证过"能到 BDS"的镜像，但它当时的 DXE.inc 被后来的
make_port 全量版本覆盖了。这个脚本把 m37 的 FD 拆开、解 LZMA FVMAIN、
列出全部 FFS GUID，再和 Binaries/pista 的 INF 对出驱动名。

    python3 tools/extract_driver_set.py dist/bisect/m37.img
"""
import lzma
import re
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BIN = REPO / "overlay/Binaries/pista"
LZMA_GUID = bytes.fromhex("98584eee143959429d6edc7bd79403cf")


def guid(b):
    return "%08X-%04X-%04X-%s-%s" % (
        struct.unpack("<I", b[0:4])[0], struct.unpack("<H", b[4:6])[0],
        struct.unpack("<H", b[6:8])[0], b[8:10].hex().upper(), b[10:16].hex().upper())


def ffs_files(buf, base=0, end=None):
    """遍历 FV（或裸 FFS 流）里的文件，返回 [(guid, type, data_off, size)]。"""
    out = []
    ext = struct.unpack_from("<H", buf, base + 0x34)[0] if buf[base + 0x28:base + 0x2C] == b"_FVH" else 0
    hlen = struct.unpack_from("<H", buf, base + 0x30)[0] if buf[base + 0x28:base + 0x2C] == b"_FVH" else 0
    if ext:
        esz = struct.unpack_from("<I", buf, base + ext + 16)[0]
        p = base + ((ext + esz + 7) & ~7)
    else:
        p = base + ((hlen + 7) & ~7)
    stop = end if end else len(buf)
    while p + 24 <= stop:
        if buf[p:p + 16] == b"\xff" * 16:
            break
        attr = buf[p + 19]
        size3 = buf[p + 20] | (buf[p + 21] << 8) | (buf[p + 22] << 16)
        if attr & 0x01:
            fsize = struct.unpack_from("<Q", buf, p + 24)[0]
            hlen_f = 32
        else:
            fsize = size3
            hlen_f = 24
        if fsize < hlen_f or p + fsize > stop:
            break
        out.append((buf[p:p + 16], buf[p + 18], p + hlen_f, fsize - hlen_f))
        p = base + ((p - base + fsize + 7) & ~7)   # 8 字节对齐是相对 FV 起始的
    return out


def sections(buf, off, size):
    end = off + size
    while off + 4 <= end:
        ssize = buf[off] | (buf[off + 1] << 8) | (buf[off + 2] << 16)
        stype = buf[off + 3]
        if ssize == 0xFFFFFF:
            ssize = struct.unpack_from("<I", buf, off + 4)[0]
            body = off + 8
        else:
            body = off + 4
        if ssize < 4 or off + ssize > end:
            break
        yield stype, body, ssize - (body - off), off
        off += (ssize + 3) & ~3


def main():
    img = Path(sys.argv[1] if len(sys.argv) > 1 else REPO / "dist/bisect/m37.img")
    d = img.read_bytes()
    ks = struct.unpack_from("<I", d, 8)[0]
    hs = struct.unpack_from("<I", d, 20)[0]
    base = (hs + 0xfff) & ~0xfff
    fd_size = struct.unpack_from("<Q", d, base + 0x10)[0]  # shim 头里的 FD_SIZE（0x10 偏移）
    # shim 尺寸随版本变化（旧版 112 B，m58 起 .balign 256 → 0x100），直接找第一个 FV 头
    shim = d.find(b"_FVH", base) - 0x28 - base
    fd = d[base + shim: base + shim + fd_size]
    print(f"{img.name}: kernel_size={ks} FD_SIZE=0x{fd_size:x}")

    guids = set()
    for fguid, ftype, foff, fsize in ffs_files(fd, 0):
        if ftype != 0x0B:          # 只关心 FV_IMAGE（FVMAIN）
            continue
        for stype, soff, ssize, sstart in sections(fd, foff, fsize):
            if stype == 0x02:      # GUID_DEFINED（LZMA）
                dguid = fd[soff:soff + 16]
                if dguid != LZMA_GUID:
                    continue
                # DataOffset 是相对**节起始**（含公共头）的偏移，不是相对 body
                doff = struct.unpack_from("<H", fd, soff + 16)[0]
                data = fd[sstart + doff: soff + ssize]
                try:
                    inner = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(data)
                except lzma.LZMAError as e:
                    print("  !! LZMA 解压失败:", e)
                    continue
                print(f"  FVMAIN 解出 {len(inner)} 字节")
                # 解出来的是节流（FV_IMAGE 节包着 FvMain），先定位里面的 FV 头
                fvb = inner.find(b"_FVH") - 0x28
                for g, t, o, s in ffs_files(inner, max(fvb, 0)):
                    guids.add((guid(g), t))

    # GUID -> 驱动名
    names = {}
    for inf in BIN.rglob("*.inf"):
        body = inf.read_text(errors="replace")
        m = re.search(r"FILE_GUID\s*=\s*([0-9A-Fa-f-]{36})", body)
        if m:
            names[m.group(1).upper()] = inf.stem

    print(f"\nFVMAIN 里 {len(guids)} 个文件：")
    known, unknown = [], []
    for g, t in sorted(guids):
        if g in names:
            known.append(names[g])
        else:
            unknown.append((g, t))
    print("  Pista 驱动/模块:", len(known))
    for n in sorted(known):
        print("   ", n)
    if unknown:
        print("  其它（EDK2 核心/Shell 等）:", len(unknown))


if __name__ == "__main__":
    main()
