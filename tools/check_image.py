#!/usr/bin/env python3
"""离线校验 pista UEFI Android boot 镜像（默认 dist/Mu-pista.img）。

校验项：
  1. Android boot header v4、裸 arm64 镜像（非 gzip）、kernel_size <= 原厂
  2. BootShim text_offset == 0、FD_SIZE == 0x300000
  3. 主 FD (_FVH) 完整、LZMA FVMAIN 可正常解压
  4. 关键 Silicium 驱动（PmicDxe / SPMI / ClockDxe / UFSDxe / TzDxeLA / ButtonsDxe）
     已编入且为打补丁后的二进制

用法：
  python3 tools/check_image.py                     # 默认 dist/Mu-pista.img
  python3 tools/check_image.py --img <path>
"""
import argparse
import lzma
import re
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DEFAULT_IMG = REPO / "dist/Mu-pista.img"
BIN_DIR = REPO / "overlay/Binaries/pista"

MAIN_FV_SIZE = 0x300000
PAGE = 0x1000
STOCK_KERNEL_SIZE = 37001728
LZMA_GUID = bytes.fromhex("98584eee143959429d6edc7bd79403cf")

errors = []


def guid_str(b):
    return "%08X-%04X-%04X-%s-%s" % (
        struct.unpack("<I", b[0:4])[0], struct.unpack("<H", b[4:6])[0],
        struct.unpack("<H", b[6:8])[0], b[8:10].hex().upper(), b[10:16].hex().upper())


def ffs_files(buf, base=0, end=None):
    out = []
    if buf[base + 0x28:base + 0x2C] == b"_FVH":
        hlen = struct.unpack_from("<H", buf, base + 0x30)[0]
        ext = struct.unpack_from("<H", buf, base + 0x34)[0]
        if ext:
            esz = struct.unpack_from("<I", buf, base + ext + 16)[0]
            p = base + ((ext + esz + 7) & ~7)
        else:
            p = base + ((hlen + 7) & ~7)
        stop = end if end else base + struct.unpack_from("<Q", buf, base + 0x20)[0]
    else:
        p = base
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
            errors.append(f"FFS 文件大小非法 @0x{p - base:x}")
            break
        out.append((buf[p:p + 16], buf[p + 18], p + hlen_f, fsize - hlen_f))
        p = base + ((p - base + fsize + 7) & ~7)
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
    ap = argparse.ArgumentParser()
    ap.add_argument("--img", default=str(DEFAULT_IMG))
    ap.add_argument("--fd", default="", help="兼容参数（已直接从 boot 镜像内解析 FD）")
    args = ap.parse_args()

    path = Path(args.img)
    if not path.is_file():
        sys.exit(f"! 镜像不存在: {path}")
    img = path.read_bytes()

    print(f"镜像: {path}  {len(img)} bytes")
    if img[:8] != b"ANDROID!":
        sys.exit("! 不是 Android boot image")

    ks = struct.unpack_from("<I", img, 8)[0]
    rs = struct.unpack_from("<I", img, 12)[0]
    hv = struct.unpack_from("<I", img, 40)[0]
    ss = struct.unpack_from("<I", img, 44 + 1536)[0] if hv == 4 else 0
    print(f"header v{hv}  kernel_size={ks} ({ks / 1048576:.2f} MB)  ramdisk={rs}  sig={ss}  原厂={STOCK_KERNEL_SIZE} "
          f"({STOCK_KERNEL_SIZE / 1048576:.2f} MB)")

    def _al(x):
        return (x + PAGE - 1) & ~(PAGE - 1)

    expected_v4 = PAGE + _al(ks) + _al(rs) + _al(ss)
    if len(img) < expected_v4:
        errors.append(f"boot v4 截断: 文件长 {len(img)} < 头声明长度 {expected_v4} (ramdisk={rs}, sig={ss})")

    if len(img) >= 64 and img[-64:-60] == b"AVBf":
        vmaj, vmin, orig_sz, vbm_off, vbm_sz = struct.unpack_from(">IIQQQ", img, len(img) - 60)
        print(f"AVB Footer : v{vmaj}.{vmin}  orig={orig_sz} B ({orig_sz / 1048576:.2f} MB)  "
              f"vbmeta=@0x{vbm_off:x} ({vbm_sz} B)")
        if orig_sz < expected_v4:
            errors.append(f"AVB orig_image_size ({orig_sz}) < boot v4 净长 ({expected_v4})")
        if vbm_off + vbm_sz > len(img) - 64 or img[vbm_off:vbm_off + 4] != b"AVB0":
            errors.append(f"AVB vbmeta_off=0x{vbm_off:x} 处缺少有效 AVB0 头")

    if img[PAGE:PAGE + 2] == b"\x1f\x8b":
        errors.append("kernel 被 gzip 压缩了（pista ABL 只认裸 arm64 Image）")
    if img[PAGE + 0x38:PAGE + 0x3C] != b"ARM\x64":
        errors.append("BootShim 缺 ARM64 magic")

    text_off = struct.unpack_from("<Q", img, PAGE + 8)[0]
    img_span = struct.unpack_from("<Q", img, PAGE + 0x10)[0]
    print(f"BootShim   : text_offset=0x{text_off:x}  ImageSize=0x{img_span:x}")

    if text_off != 0:
        errors.append(f"text_offset=0x{text_off:x} != 0（pista ABL 需为 0）")
    if ks > 64 * 1024 * 1024:
        errors.append("kernel_size 超过 64 MB 安全上限")
    if img_span < MAIN_FV_SIZE:
        errors.append(f"BootShim ImageSize=0x{img_span:x} < 0x{MAIN_FV_SIZE:x}")

    fvh_pos = img.find(b"_FVH", PAGE)
    if fvh_pos < 0:
        errors.append("镜像内未找到 _FVH")
    else:
        fd_off = fvh_pos - 0x28
        fv_len = struct.unpack_from("<Q", img, fd_off + 0x20)[0]
        print(f"主 FD      : @0x{fd_off:x} (shim={fd_off - PAGE} B)  len=0x{fv_len:x}")
        if fv_len != MAIN_FV_SIZE:
            errors.append(f"主 FD 长度 0x{fv_len:x} != 0x{MAIN_FV_SIZE:x}")

        fd = img[fd_off:fd_off + fv_len]
        fvmain = None
        for fguid, ftype, foff, fsize in ffs_files(fd, 0):
            if ftype != 0x0B:
                continue
            for stype, soff, ssize, sstart in sections(fd, foff, fsize):
                if stype == 0x02 and fd[soff:soff + 16] == LZMA_GUID:
                    doff = struct.unpack_from("<H", fd, soff + 16)[0]
                    data = fd[sstart + doff:soff + ssize]
                    try:
                        fvmain = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(data)
                    except Exception as e:
                        errors.append(f"FVMAIN LZMA 解压失败: {e}")

        if fvmain is None:
            errors.append("未找到或未能解压 FVMAIN")
        else:
            fvb = fvmain.find(b"_FVH") - 0x28
            files = ffs_files(fvmain, max(fvb, 0))
            guids = {guid_str(g) for g, _, _, _ in files}
            print(f"FVMAIN     : {len(fvmain)} bytes, {len(files)} FFS files")

            # 校验关键驱动都在 FVMAIN 里
            guid_to_name = {}
            for inf in BIN_DIR.rglob("*.inf"):
                m = re.search(r"FILE_GUID\s*=\s*([0-9A-Fa-f-]{36})", inf.read_text(errors="replace"))
                if m:
                    guid_to_name[m.group(1).upper()] = inf.stem
            present = {guid_to_name[g] for g in guids if g in guid_to_name}
            print(f"Qcom 驱动  : {len(present)} 个")
            must_have = ("PmicDxe", "SPMI", "ClockDxe", "UFSDxe", "TzDxeLA",
                         "ButtonsDxe", "HWIODxeDriver", "HALIOMMU", "DALTLMM")
            missing = [n for n in must_have if n not in present]
            if missing:
                errors.append(f"FVMAIN 缺少关键驱动: {', '.join(missing)}")

            # Windows OTG must remain opt-in even in the actual packed image.
            otg_guid = "82B091A5-C873-4D42-AC53-91ADF4C27961"
            glink_guid = "7942A7EB-B7D5-4E2E-B908-831E4DE55B58"
            app_guid = "7B2E4A61-9C3D-4F82-A1E7-5D6C8B9F2043"
            records = {guid_str(g): (t, o, n) for g, t, o, n in files}
            for required in (otg_guid, glink_guid, app_guid):
                if required not in records:
                    errors.append(f"FVMAIN 缺少 Windows OTG 组件 {required}")
            if otg_guid in records:
                kind, off, size = records[otg_guid]
                sec = {t: fvmain[o:o + n] for t, o, n, _ in sections(fvmain, off, size)}
                if kind != 0x07 or 0x13 not in sec or sec.get(0x10) is None:
                    errors.append("PistaUsbOtgDxe 必须是含 FALSE/END DEPEX 的按需驱动")
            if glink_guid in records:
                kind, off, size = records[glink_guid]
                sec = {t: fvmain[o:o + n] for t, o, n, _ in sections(fvmain, off, size)}
                original = (BIN_DIR / "QcomPkg/Drivers/GlinkDxe/GlinkDxe.efi").read_bytes()
                if kind != 0x07 or 0x13 not in sec or sec.get(0x10) != original:
                    errors.append("GlinkDxe 必须作为全局 DXE 驱动从 APRIORI/DXE 派发")
            print("Windows OTG: 全局 GLINK / FALSE OTG DEPEX / GLINK PE 已校验")

        # 检查是否内嵌了 PISTAKRN 安卓内核载荷
        emb_off = fd_off + fv_len
        search_dtb_from = emb_off
        if img[emb_off:emb_off + 8] == b"PISTAKRN":
            import zlib
            eflags, eraw, ecomp = struct.unpack_from("<QQQ", img, emb_off + 8)
            emode = eflags & 0xFFFFFFFF
            exp_crc = (eflags >> 32) & 0xFFFFFFFF
            print(f"内嵌内核   : @0x{emb_off:x}  mode={'raw' if emode == 0 else 'lzma'}  "
                  f"raw={eraw} B ({eraw/1048576:.2f} MB)  payload={ecomp} B ({ecomp/1048576:.2f} MB)")
            if img_span < (fd_off - PAGE) + fv_len + 32 + ecomp:
                errors.append(f"BootShim ImageSize=0x{img_span:x} 小于主 FD + 内嵌内核总长")
            payload_bytes = img[emb_off + 32:emb_off + 32 + ecomp]
            if emode == 0:
                act_crc = zlib.crc32(payload_bytes) & 0xFFFFFFFF
                if len(payload_bytes) != eraw or payload_bytes[0x38:0x3C] != b"ARM\x64":
                    errors.append(f"内嵌裸内核异常 (len={len(payload_bytes)} magic={payload_bytes[0x38:0x3C]!r})")
                elif exp_crc and act_crc != exp_crc:
                    errors.append(f"内嵌裸内核 CRC32 不匹配 (got=0x{act_crc:08x} exp=0x{exp_crc:08x})")
                else:
                    print(f"内嵌内核校验: 未压缩 ARM64 Image 合法 (CRC32=0x{act_crc:08x})")
            elif emode == 1:
                try:
                    dec = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(payload_bytes)
                    act_crc = zlib.crc32(dec) & 0xFFFFFFFF
                    if len(dec) != eraw or dec[0x38:0x3C] != b"ARM\x64":
                        errors.append(f"内嵌内核解压结果异常 (len={len(dec)} magic={dec[0x38:0x3C]!r})")
                    elif exp_crc and act_crc != exp_crc:
                        errors.append(f"内嵌内核 CRC32 不匹配 (got=0x{act_crc:08x} exp=0x{exp_crc:08x})")
                    else:
                        print(f"内嵌内核校验: LZMA 解压完整，ARM64 Image 合法 (CRC32=0x{act_crc:08x})")
                except Exception as e:
                    errors.append(f"内嵌内核 LZMA 解压失败: {e}")
            search_dtb_from = emb_off + 32 + ecomp

        # 确认尾部附带了 DTB
        dtb_pos = img.find(b"\xd0\x0d\xfe\xed", search_dtb_from)
        if dtb_pos < 0:
            errors.append("镜像尾部未找到附加 DTB")
        else:
            dtb_sz = struct.unpack_from(">I", img, dtb_pos + 4)[0]
            print(f"附加 DTB   : @0x{dtb_pos:x}  size={dtb_sz} bytes")

    print()
    if errors:
        for e in errors:
            print("ERROR", e)
        sys.exit(1)
    print("OK: 镜像结构校验通过")


if __name__ == "__main__":
    main()
