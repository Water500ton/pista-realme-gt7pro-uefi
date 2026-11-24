#!/usr/bin/env python3
"""把内核 Image / DTB 复制进 pistaPkg/Payload，供 FV.PISTA_PAYLOAD 打包。

用法:
    python3 tools/sync_payload.py                 # 默认: out/boot/Image + 板级 DTB
    python3 tools/sync_payload.py --kernel K --dtb D
    python3 tools/sync_payload.py --check         # 只校验当前负载能否塞进 40 MB 卷

规则（与 pista.fdf 保持一致，脚本会读 fdf 做交叉校验）:
    PAYLOAD_FV_SIZE = 0x02800000 (40 MB)
    需要预留 FFS 文件头 + 段头 + 对齐的余量，所以负载总和必须 < 39 MB。
"""
import argparse
import lzma
import re
import shutil
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
PKG = REPO / "overlay/Platforms/Realme/pistaPkg"
MIRROR_PKG = REPO / "Mu-Silicium/Platforms/Realme/pistaPkg"
PAYLOAD = PKG / "Payload"
FDF = PKG / "pista.fdf"
TOML = REPO / "overlay/Resources/Configs/pista.toml"

FS_OVERHEAD = 0x10000          # FFS 头 + 段头 + 对齐余量
ARM64_MAGIC = 0x644D5241       # "ARM\\x64" @ 0x38
FDT_MAGIC = 0xD00DFEED


def fdf_sizes():
    text = FDF.read_text()
    main = re.search(r"DEFINE\s+MAIN_FV_SIZE\s*=\s*(0x[0-9A-Fa-f]+)", text)
    pay = re.search(r"DEFINE\s+PAYLOAD_FV_SIZE\s*=\s*(0x[0-9A-Fa-f]+)", text)
    if not main or not pay:
        sys.exit("! pista.fdf 里找不到 MAIN_FV_SIZE / PAYLOAD_FV_SIZE")
    return int(main.group(1), 16), int(pay.group(1), 16)


def toml_fd_size():
    text = TOML.read_text()
    m = re.search(r"^size\s*=\s*(0x[0-9A-Fa-f]+)", text, re.M)
    if not m:
        sys.exit("! pista.toml 里找不到 [uefi_fd] size")
    return int(m.group(1), 16)


def check_kernel(path: Path):
    """校验 arm64 Image 头 + PE 段完整性。

    注意 image_size (0x10) 含 .bss，可以大于文件长度；真正要求是
    "文件覆盖所有段的 raw data"，也就是 PE 的 SizeOfImage 语义。
    """
    data = path.read_bytes()
    if len(data) < 0x40:
        sys.exit(f"! {path} 太小，不是内核 Image")
    if struct.unpack_from("<I", data, 0x38)[0] != ARM64_MAGIC:
        sys.exit(f"! {path} 不是 arm64 Image（0x38 处没有 ARM\\x64）")
    image_size = struct.unpack_from("<I", data, 0x10)[0]
    has_pe = data[:2] == b"MZ" and struct.unpack_from("<I", data, 0x3C)[0] != 0
    if not has_pe:
        return len(data), image_size, False

    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        sys.exit(f"! {path} PE 头损坏")
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        sys.exit(f"! {path} 不是 PE32+")
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    sec = opt + struct.unpack_from("<H", data, pe + 20)[0]
    for i in range(nsec):
        o = sec + i * 40
        rawsize, rawoff = struct.unpack_from("<II", data, o + 16)
        if rawoff + rawsize > len(data):
            name = data[o:o + 8].rstrip(b"\0").decode(errors="replace")
            sys.exit(f"! {path} 段 {name} 被截断 (0x{rawoff + rawsize:x} > {len(data)})")
    if size_of_image != image_size:
        print(f"! 警告: PE SizeOfImage 0x{size_of_image:x} != Image image_size 0x{image_size:x}",
              file=sys.stderr)
    return len(data), image_size, has_pe


def patch_pe_for_uefi(data: bytearray) -> bool:
    """把 SectionAlignment 从 64 KB 降到 4 KB。

    arm64 内核链接时按 64 KB 段对齐，但 Mu 的 post-build PE 校验
    （.pytool/Plugin/ImageValidation，ARM64 DEFAULT ALIGNMENT == 0x1000）
    会拒绝这种镜像。内核各段的 vaddr 都是 64 KB 对齐、长度都是 4 KB 倍数，
    所以把对齐改成 4 KB 后 DxeCore 的 PE loader 算出来的段布局完全一样，
    EFI stub 也不需要重定位信息以外的东西。
    """
    if data[:2] != b"MZ":
        return False
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if pe + 24 > len(data) or data[pe:pe + 4] != b"PE\0\0":
        return False
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        return False
    section_align, file_align = struct.unpack_from("<II", data, opt + 32)
    if section_align == 0x1000:
        return False
    if section_align % 0x1000 or file_align % 0x200:
        sys.exit(f"! 意外的段对齐: section=0x{section_align:x} file=0x{file_align:x}")
    hdr_size = struct.unpack_from("<H", data, pe + 20)[0]
    sec = opt + hdr_size
    for i in range(nsec):
        vaddr = struct.unpack_from("<I", data, sec + i * 40 + 12)[0]
        if vaddr % 0x1000:
            sys.exit(f"! 段 {i} vaddr=0x{vaddr:x} 不是 4 KB 对齐，放弃改对齐")
    struct.pack_into("<I", data, opt + 32, 0x1000)
    return True


def check_dtb(path: Path):
    data = path.read_bytes()
    if len(data) < 0x40 or struct.unpack_from(">I", data, 0)[0] != FDT_MAGIC:
        sys.exit(f"! {path} 不是 FDT blob")
    return len(data)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kernel", default=str(REPO / "out/boot/Image"))
    ap.add_argument("--dtb", default=str(PKG / "FdtBlob/sm8750-realme-pista.dtb"))
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    main_sz, pay_sz = fdf_sizes()
    fd_sz = toml_fd_size()
    if main_sz + pay_sz != fd_sz:
        sys.exit(
            f"! 尺寸不一致: MAIN(0x{main_sz:x}) + PAYLOAD(0x{pay_sz:x}) "
            f"= 0x{main_sz + pay_sz:x} != toml FD size 0x{fd_sz:x}"
        )

    kernel = Path(args.kernel)
    dtb = Path(args.dtb)
    if not kernel.is_file():
        sys.exit(f"! 内核不存在: {kernel}")
    if not dtb.is_file():
        sys.exit(f"! DTB 不存在: {dtb}")

    ksz, image_size, has_pe = check_kernel(kernel)
    dsz = check_dtb(dtb)
    need = ksz + dsz + FS_OVERHEAD

    image = bytearray(kernel.read_bytes())
    if patch_pe_for_uefi(image):
        print("  SectionAlignment 64K -> 4K（满足 Mu PE 校验）")
    else:
        print("  SectionAlignment 已是 4K / 无 PE 头，未改动")

    # 内核用 LZMA 存进固件（ABL 不接受 40 MB 级的 boot 镜像，
    # 原厂 kernel_size 只有 35 MB；应用侧用 Mu 自带的 LZMA SDK 解压）
    # preset 6 => 8 MB 字典（解压时 Mu 要按字典大小分配内存；preset 9 是 64 MB，没必要）
    packed = bytearray(lzma.compress(bytes(image), format=lzma.FORMAT_ALONE, preset=6 | lzma.PRESET_EXTREME))
    # Python 写的是“长度未知”(0xFFFF...)，改成真实长度：应用侧按头里的长度分配缓冲
    packed[5:13] = len(image).to_bytes(8, "little")
    packed = bytes(packed)
    need = len(packed) + dsz + FS_OVERHEAD

    print(f"FD          : 0x{fd_sz:x}  (main 0x{main_sz:x} + payload 0x{pay_sz:x})")
    print(f"kernel      : {kernel}  {ksz} bytes (image_size 0x{image_size:x}, EFI stub: {'yes' if has_pe else 'NO'})")
    dict_size = int.from_bytes(packed[1:5], "little")
    print(f"  LZMA      : {len(packed)} bytes ({len(packed) * 100 // ksz}% of raw), 字典 {dict_size // 1024 // 1024} MB")
    print(f"dtb         : {dtb}  {dsz} bytes")
    print(f"payload FV  : {need} / {pay_sz} bytes ({need * 100 // pay_sz}% used)")
    print(f"boot img 预计: {main_sz + pay_sz + dsz} bytes  (原厂 kernel_size 37001728)")

    if need > pay_sz:
        sys.exit("! LZMA 内核 + DTB 超出 FV.PISTA_PAYLOAD，需调大 PAYLOAD_FV_SIZE 和 toml size")
    if not has_pe:
        print("! 警告: 内核没有 PE 头，LinuxLoaderApp 的 EFI stub 路径会失败", file=sys.stderr)

    if args.check:
        return

    PAYLOAD.mkdir(parents=True, exist_ok=True)
    old = PAYLOAD / "linux-kernel.bin"
    if old.exists():
        old.unlink()
    (PAYLOAD / "linux-kernel.lzma").write_bytes(packed)
    shutil.copyfile(dtb, PAYLOAD / "linux-dtb.bin")
    (PAYLOAD / "MANIFEST.txt").write_text(
        f"kernel={kernel.name} raw={ksz} lzma={len(packed)}\n"
        f"dtb={dtb.name} size={dsz}\n"
        f"payload_fv_size=0x{pay_sz:x} total_fd=0x{fd_sz:x}\n"
    )
    print(f"+ {PAYLOAD/'linux-kernel.lzma'}")
    print(f"+ {PAYLOAD/'linux-dtb.bin'}")

    # 构建直接吃 Mu-Silicium 里的副本，同步一份
    if MIRROR_PKG.is_dir() and MIRROR_PKG.resolve() != PKG.resolve():
        dst = MIRROR_PKG / "Payload"
        dst.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(PAYLOAD / "linux-kernel.lzma", dst / "linux-kernel.lzma")
        shutil.copyfile(dtb, dst / "linux-dtb.bin")
        shutil.copyfile(PAYLOAD / "MANIFEST.txt", dst / "MANIFEST.txt")
        print(f"+ {dst}/ (构建目录镜像)")


if __name__ == "__main__":
    main()
