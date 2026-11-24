#!/usr/bin/env python3
"""从 Android boot v4 三件套 (boot.img + init_boot.img + vendor_boot.img)
解包出适用于 UEFI ESP / GRUB / systemd-boot / EFI stub 启动的素材：

  - Image.efi         : 裸 ARM64 内核（已含 EFI stub MZ+ARM64；同步修复 PE SectionAlignment=0x1000）
  - initrd.img        : 合并好的 initramfs（vendor platform ramdisk + generic init_boot ramdisk，
                        以及单独拆出的 vendor_ramdisk_*.img 和 generic_ramdisk.img）
  - pista.dtb         : 从 vendor_boot.img 筛出的匹配 DTB（及全部 FDT 列表，另提供合成板级 DTB）
  - cmdline.txt       : vendor_boot cmdline + bootconfig 参考
  - grub.cfg          : 可直接放进 ESP 的 GRUB 配置模板

用法：
  python3 tools/unpack_esp_boot.py \
      --boot ~/Downloads/boot.img \
      --init-boot ~/Downloads/init_boot.img \
      --vendor-boot ~/Downloads/vendor_boot.img \
      --out dist/esp_linux
"""
import argparse
import os
import shutil
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FALLBACK_DTB = REPO / "overlay/Platforms/Realme/pistaPkg/FdtBlob/sm8750-realme-pista.dtb"


def align_up(x: int, page: int) -> int:
    return (x + page - 1) & ~(page - 1)


def patch_pe_alignment(buf: bytearray) -> tuple[int, int]:
    """Mu 的 PE 加载器要求 ARM64 段对齐为 0x1000 且带 NX_COMPAT (0x0100)。"""
    pe = struct.unpack_from("<I", buf, 0x3C)[0]
    if buf[pe:pe + 4] != b"PE\0\0":
        raise ValueError("内核缺少 PE 头")
    old_align = struct.unpack_from("<I", buf, pe + 24 + 32)[0]
    old_dll = struct.unpack_from("<H", buf, pe + 24 + 70)[0]
    if old_align != 0x1000:
        struct.pack_into("<I", buf, pe + 24 + 32, 0x1000)
    if not (old_dll & 0x0100):
        struct.pack_into("<H", buf, pe + 24 + 70, old_dll | 0x0100)
    return old_align, old_dll


def scan_dtbs(blob: bytes):
    """扫描串联的 FDT blob，返回 [(offset, size, model, compatible)]。"""
    out = []
    pos = 0
    n = len(blob)
    while pos + 40 <= n:
        idx = blob.find(b"\xd0\x0d\xfe\xed", pos)
        if idx < 0:
            break
        totalsize = struct.unpack_from(">I", blob, idx + 4)[0]
        if totalsize < 40 or idx + totalsize > n:
            pos = idx + 4
            continue
        chunk = blob[idx:idx + totalsize]
        # 轻量提取 model / compatible 可打印字符串
        model = ""
        compat = ""
        m_pos = chunk.find(b"qcom,")
        if m_pos > 0:
            end = chunk.find(b"\x00", m_pos)
            compat = chunk[m_pos:min(end, m_pos + 80)].decode(errors="replace")
        out.append((idx, totalsize, compat))
        pos = idx + totalsize
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--boot", required=True)
    ap.add_argument("--init-boot", required=True)
    ap.add_argument("--vendor-boot", required=True)
    ap.add_argument("--out", default=str(REPO / "dist/esp_linux"))
    args = ap.parse_args()

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "parts").mkdir(exist_ok=True)

    # 1) boot.img -> Image.efi
    boot_data = Path(args.boot).read_bytes()
    if boot_data[:8] != b"ANDROID!":
        sys.exit("boot.img 不是 ANDROID! 镜像")
    ks, boot_rs, _, _ = struct.unpack_from("<4I", boot_data, 8)
    kernel = bytearray(boot_data[0x1000:0x1000 + ks])
    if kernel[:2] != b"MZ" or kernel[0x38:0x3C] != b"ARM\x64":
        sys.exit("boot.img 内核缺少 ARM64 EFI stub 头 (MZ + ARMd)")
    old_align, old_dll = patch_pe_alignment(kernel)
    (out / "Image.efi").write_bytes(bytes(kernel))
    print(f"[+] Image.efi       : {len(kernel)} bytes "
          f"(SectionAlignment 0x{old_align:x}->0x1000, DllChar=0x{old_dll:04x})")

    # 2) init_boot.img -> generic ramdisk
    ib_data = Path(args.init_boot).read_bytes()
    if ib_data[:8] != b"ANDROID!":
        sys.exit("init_boot.img 不是 ANDROID! 镜像")
    ib_ks, ib_rs, _, _ = struct.unpack_from("<4I", ib_data, 8)
    ib_rd_off = 0x1000 + align_up(ib_ks, 0x1000)
    generic_rd = ib_data[ib_rd_off:ib_rd_off + ib_rs]
    (out / "parts/generic_ramdisk.img").write_bytes(generic_rd)
    print(f"[+] generic_ramdisk : {len(generic_rd)} bytes (head={generic_rd[:4].hex()})")

    # 3) vendor_boot.img -> vendor ramdisk table, dtb, cmdline, bootconfig
    vb = Path(args.vendor_boot).read_bytes()
    if vb[:8] != b"VNDRBOOT":
        sys.exit("vendor_boot.img 不是 VNDRBOOT 镜像")
    hv, page, k_addr, rd_addr, vrd_sz = struct.unpack_from("<5I", vb, 8)
    cmdline = vb[28:28 + 2048].split(b"\x00", 1)[0].decode(errors="replace").strip()
    hdr_sz, dtb_sz, dtb_addr = struct.unpack_from("<IIQ", vb, 28 + 2048 + 4 + 16)
    vram_tbl_sz, vram_tbl_cnt, vram_tbl_ent, bootcfg_sz = struct.unpack_from(
        "<4I", vb, 28 + 2048 + 4 + 16 + 16
    )

    o_hdr = align_up(hdr_sz, page)
    o_rd = o_hdr + align_up(vrd_sz, page)
    o_dtb = o_rd + align_up(dtb_sz, page)
    o_tbl = o_dtb + align_up(vram_tbl_sz, page)

    vrd_blob = vb[o_hdr:o_hdr + vrd_sz]
    dtb_blob = vb[o_rd:o_rd + dtb_sz]
    tbl_blob = vb[o_dtb:o_dtb + vram_tbl_sz]
    bootcfg = vb[o_tbl:o_tbl + bootcfg_sz].decode(errors="replace").strip()

    print(f"[+] vendor_boot v{hv} : vrd={vrd_sz} B ({vram_tbl_cnt} entries), "
          f"dtb={dtb_sz} B, bootconfig={bootcfg_sz} B")

    # 解析 vendor_ramdisk_table（v4）
    # entry: uint32 size, uint32 offset, uint32 type (1=platform,2=recovery,3=dlkm), char name[32], uint32 board_id[16]
    merged_rd = bytearray()
    type_names = {0: "none", 1: "platform", 2: "recovery", 3: "dlkm"}
    if vram_tbl_cnt > 0 and vram_tbl_ent >= 44:
        for i in range(vram_tbl_cnt):
            eb = tbl_blob[i * vram_tbl_ent:(i + 1) * vram_tbl_ent]
            esize, eoff, etype = struct.unpack_from("<3I", eb, 0)
            ename = eb[12:44].split(b"\x00", 1)[0].decode(errors="replace") or f"entry{i}"
            tname = type_names.get(etype, f"type{etype}")
            chunk = vrd_blob[eoff:eoff + esize]
            fname = f"vendor_ramdisk_{i}_{tname}_{ename}.img"
            (out / "parts" / fname).write_bytes(chunk)
            print(f"    ramdisk[{i}] type={tname:8s} name={ename:16s} size={esize:9d} head={chunk[:4].hex()}")
            # 正常引导拼接 platform + dlkm（不把 recovery 混进去）
            if etype in (1, 3):
                merged_rd += chunk
    else:
        (out / "parts/vendor_ramdisk_all.img").write_bytes(vrd_blob)
        merged_rd += vrd_blob

    merged_rd += generic_rd
    (out / "initrd.img").write_bytes(bytes(merged_rd))
    print(f"[+] initrd.img      : {len(merged_rd)} bytes (vendor platform+dlkm + generic)")

    # 4) DTB 提取
    dtbs = scan_dtbs(dtb_blob)
    print(f"[+] vendor_boot dtb : 扫描到 {len(dtbs)} 个 FDT")
    for idx, (off, sz, compat) in enumerate(dtbs):
        (out / "parts" / f"dtb_{idx:02d}.dtb").write_bytes(dtb_blob[off:off + sz])
        print(f"    dtb[{idx:02d}] size={sz:7d}  compat={compat}")

    # 优先使用已合并好 pista DTBO 的板级 DTB（若存在），同时把 vendor_boot 原始 dtb 保留在 parts/
    if FALLBACK_DTB.is_file():
        shutil.copyfile(FALLBACK_DTB, out / "pista.dtb")
        print(f"[+] pista.dtb       : 已复制合并板级 DTB ({(out / 'pista.dtb').stat().st_size} bytes)")
    elif dtbs:
        off, sz, _ = dtbs[0]
        (out / "pista.dtb").write_bytes(dtb_blob[off:off + sz])
        print(f"[+] pista.dtb       : 使用 vendor_boot dtb[0] ({sz} bytes)")

    # 5) cmdline + bootconfig + grub.cfg
    (out / "cmdline.txt").write_text(
        f"# vendor_boot cmdline:\n{cmdline}\n\n# bootconfig:\n{bootcfg}\n",
        encoding="utf-8",
    )

    grub_cfg = f"""set timeout=5
set default=0

menuentry "Pista Linux (ESP /boot/Image.efi + initrd.img)" {{
    devicetree /boot/pista.dtb
    linux /boot/Image.efi console=tty0 loglevel=7 ignore_loglevel {cmdline}
    initrd /boot/initrd.img
}}

menuentry "Pista Linux (EFI stub minimal cmdline)" {{
    devicetree /boot/pista.dtb
    linux /boot/Image.efi console=tty0 earlycon loglevel=7 rootwait rw
    initrd /boot/initrd.img
}}
"""
    (out / "grub.cfg").write_text(grub_cfg, encoding="utf-8")
    print(f"[+] 已写出 cmdline.txt 与 grub.cfg 到 {out}")


if __name__ == "__main__":
    main()
