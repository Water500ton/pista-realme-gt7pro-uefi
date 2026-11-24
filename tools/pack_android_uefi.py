#!/usr/bin/env python3
"""将 Mu-Silicium UEFI 镜像与原厂/自编译 Android boot.img 打包为免切槽单文件镜像（内核不压缩，带完整 96 MB AVB footer）。

布局（Android boot v4，ramdisk_size=0，signature_size=0，与实机 boot_a 一致）：
  [Header v4 (4 KB)]            ramdisk_size=0, signature_size=0
  [BootShim]                    ARM64 ImageSize 更新为 BootShim + 3 MB FD + 内嵌内核总长
  [SILICIUM_UEFI.fd]            固定 3 MB (0x300000)，BootShim 拷到 0xA7100000
  [PISTAKRN 32B + 裸 ARM64 内核] 未压缩原厂/自编译 Android 内核（带 CRC32 校验）
  [pista DTB]                   原末尾附加 DTB
  [AVB0 + 零填充 + AVBf (96 MB)] 完整 96 MB 分区镜像，确保 fastboot flash boot_a 覆盖分区尾部的旧 AVBf

用法：
  python3 tools/pack_android_uefi.py \
      --uefi-img dist/Mu-pista.img \
      --android-boot android_boot/boot.img \
      --out dist/Mu-pista-android.img
"""
import argparse
import hashlib
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

PAGE = 0x1000
MAIN_FV_SIZE = 0x300000
EMB_MAGIC = b"PISTAKRN"
EMB_FLAG_RAW = 0
MAX_EMB_TOTAL = 0x04000000  # 64 MB
DEFAULT_BOOT_PART_SIZE = 96 * 1024 * 1024  # 100,663,296 B (pista boot_a)


def align_up(x: int, a: int) -> int:
    return (x + a - 1) & ~(a - 1)


def extract_android_kernel(path: Path) -> bytes:
    raw = path.read_bytes()
    if len(raw) >= PAGE + 64 and raw[:8] == b"ANDROID!":
        ksz, rsz, osver, hsz, _, _, _, _, hver = struct.unpack_from("<IIIIIIIII", raw, 8)
        if hver not in (3, 4):
            sys.exit(f"! 不支持的 Android boot header v{hver}: {path}")
        if ksz < 16 * 1024 * 1024 or PAGE + ksz > len(raw):
            sys.exit(f"! 无效的 Android kernel_size={ksz} ({path})")
        kernel = raw[PAGE:PAGE + ksz]
    else:
        kernel = raw

    if len(kernel) < 64 or kernel[0x38:0x3C] != b"ARM\x64":
        sys.exit(f"! {path} 中的内核不是未压缩 ARM64 Image")
    return kernel


def extract_avb_metadata(android_path: Path):
    """从参考 boot_a.img 中读取分区大小和 AVB 属性（os_version/fingerprint/security_patch）。"""
    part_size = DEFAULT_BOOT_PART_SIZE
    props = []
    if shutil.which("avbtool") is None:
        return part_size, props
    res = subprocess.run(
        ["avbtool", "info_image", "--image", str(android_path)],
        capture_output=True, text=True
    )
    if res.returncode != 0:
        return part_size, props
    m_sz = re.search(r"Image size:\s+(\d+)\s+bytes", res.stdout)
    if m_sz:
        sz = int(m_sz.group(1))
        if sz >= 64 * 1024 * 1024:
            part_size = sz
    for m_p in re.finditer(r"Prop:\s+([^\s]+)\s+->\s+'([^']*)'", res.stdout):
        props.append((m_p.group(1), m_p.group(2)))
    return part_size, props


def ensure_rsa4096_key(key_path: Path) -> Path:
    if key_path.is_file():
        return key_path
    key_path.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        ["openssl", "genrsa", "-out", str(key_path), "4096"],
        check=True, capture_output=True
    )
    return key_path


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--uefi-img", default="dist/Mu-pista.img")
    ap.add_argument("--android-boot", default="android_boot/boot.img")
    ap.add_argument("--out", default="dist/Mu-pista-android.img")
    ap.add_argument("--avb-key", default="out/avb_boot_rsa4096.pem")
    ap.add_argument("--no-avb", action="store_true", help="跳过 AVB footer（仅用于调试）")
    args = ap.parse_args()

    uefi_path = Path(args.uefi_img)
    if not uefi_path.is_file() and args.uefi_img == "dist/Mu-pista.img":
        fallback = Path("Mu-Silicium/Mu-pista.img")
        if fallback.is_file():
            uefi_path = fallback
    android_path = Path(args.android_boot)
    if not android_path.is_file() and args.android_boot == "android_boot/boot.img":
        for cand in ("android_boot/boot_a.img", "android_boot/boot_b.img"):
            if Path(cand).is_file():
                android_path = Path(cand)
                break
    out_path = Path(args.out)

    if not uefi_path.is_file():
        sys.exit(f"! 缺少基础 UEFI 镜像: {uefi_path}")
    if not android_path.is_file():
        sys.exit(f"! 缺少 Android boot 镜像: {android_path}")

    uefi = uefi_path.read_bytes()
    if uefi[:8] != b"ANDROID!":
        sys.exit(f"! {uefi_path} 不是 Android boot 镜像")

    orig_ks = struct.unpack_from("<I", uefi, 8)[0]
    hver = struct.unpack_from("<I", uefi, 40)[0]
    if hver != 4:
        sys.exit(f"! 期望 header v4，实际 v{hver}")

    k_blob = uefi[PAGE:PAGE + orig_ks]

    # 定位 BootShim 与 3 MB 主 FD (_FVH @ +0x28)
    fvh = k_blob.find(b"_FVH")
    if fvh < 0x28:
        sys.exit("! 在基础 UEFI 镜像内未找到 _FVH")
    shim_len = fvh - 0x28
    if shim_len % 16 != 0:
        sys.exit(f"! BootShim 长度 {shim_len} 不是 16 字节对齐")

    shim = bytearray(k_blob[:shim_len])
    main_fd = k_blob[shim_len:shim_len + MAIN_FV_SIZE]
    if len(main_fd) != MAIN_FV_SIZE:
        sys.exit(f"! 主 FD 长度异常: 0x{len(main_fd):x}")

    # 保留原镜像尾部 DTB（如果存在）
    tail_after_fd = k_blob[shim_len + MAIN_FV_SIZE:]
    dtb_pos = tail_after_fd.find(b"\xd0\x0d\xfe\xed")
    trailing_dtb = tail_after_fd[dtb_pos:] if dtb_pos >= 0 else b""

    # 提取未压缩 Android 内核
    android_kernel = extract_android_kernel(android_path)
    raw_sha = hashlib.sha256(android_kernel).hexdigest()
    raw_crc32 = zlib.crc32(android_kernel) & 0xFFFFFFFF
    print(f"[*] Android 内核 : {len(android_kernel)} B ({len(android_kernel)/1048576:.2f} MB)  "
          f"crc32=0x{raw_crc32:08x}  sha256={raw_sha[:16]}...")

    emb_total = 32 + len(android_kernel)
    if emb_total > MAX_EMB_TOTAL:
        sys.exit(f"! 内嵌内核 ({emb_total} B) 超出 64 MB 上限")

    emb_flags = EMB_FLAG_RAW | (raw_crc32 << 32)
    emb_hdr = struct.pack("<8sQQQ", EMB_MAGIC, emb_flags, len(android_kernel), len(android_kernel))
    emb_block = emb_hdr + android_kernel
    emb_pad = b"\x00" * (align_up(len(emb_block), 16) - len(emb_block))

    # 更新 BootShim ARM64 头 ImageSize (+0x10)，让 ABL 为 [BootShim + 3 MB FD + 裸内核] 预留完整内存
    load_span = align_up(shim_len + MAIN_FV_SIZE + len(emb_block) + len(emb_pad), PAGE)
    struct.pack_into("<Q", shim, 0x10, load_span)

    new_kernel = bytes(shim) + main_fd + emb_block + emb_pad + trailing_dtb

    # 构造干净的 Android boot_img_hdr_v4（与实机 boot_a 完全一致：ramdisk_size=0, signature_size=0）
    hdr_page = bytearray(PAGE)
    struct.pack_into(
        "<8sIIIIIIIII1536sI",
        hdr_page,
        0,
        b"ANDROID!",
        len(new_kernel),  # kernel_size
        0,                # ramdisk_size (init_boot 承载 ramdisk，boot_a 为 0)
        0,                # os_version (由 AVB props 声明)
        1584,             # header_size (boot_img_hdr_v4)
        0, 0, 0, 0,       # reserved[4]
        4,                # header_version
        b"",              # cmdline
        0,                # signature_size
    )

    k_pad = b"\x00" * (align_up(len(new_kernel), PAGE) - len(new_kernel))
    raw_boot_img = bytes(hdr_page) + new_kernel + k_pad

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(raw_boot_img)

    print(f"[+] 内嵌模式     : 未压缩裸 ARM64 Image (零解压耗时)")
    print(f"[+] BootShim Span: 0x{load_span:x} ({load_span/1048576:.2f} MB)")
    print(f"[+] Boot v4 净长 : {len(raw_boot_img)} B ({len(raw_boot_img)/1048576:.2f} MB)  "
          f"(ramdisk_size=0, signature_size=0)")

    if not args.no_avb:
        if shutil.which("avbtool") is None:
            sys.exit("! 缺少 avbtool，无法生成 96 MB AVB hash footer")
        part_size, props = extract_avb_metadata(android_path)
        key_path = ensure_rsa4096_key(Path(args.avb_key))
        cmd = [
            "avbtool", "add_hash_footer",
            "--image", str(out_path),
            "--partition_size", str(part_size),
            "--partition_name", "boot",
            "--algorithm", "SHA256_RSA4096",
            "--key", str(key_path),
            "--rollback_index", "0",
        ]
        for k, v in props:
            cmd.extend(["--prop", f"{k}:{v}"])
        subprocess.run(cmd, check=True)
        final_sz = out_path.stat().st_size
        print(f"[+] AVB Footer   : SHA256_RSA4096, partition_size={part_size} B "
              f"({part_size/1048576:.2f} MB), props={len(props)}")
        print(f"[+] 输出镜像     : {out_path}  {final_sz} B ({final_sz/1048576:.2f} MB)")
    else:
        print(f"[+] 输出镜像     : {out_path}  {len(raw_boot_img)} B ({len(raw_boot_img)/1048576:.2f} MB) (无 AVB)")


if __name__ == "__main__":
    main()
