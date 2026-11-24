#!/usr/bin/env python3
"""把主固件 FD + 内核载荷 FD 打成一张 Android boot 镜像（header v4）。

为什么要自己打包：build_uefi.py 的 mkbootimg 流程只能放"shim+FD+DTB"，
而我们需要 [shim][主 FD 3 MB][pad][载荷 FD 13 MB]，并且主 FD 必须保持 3 MB
（ABL 的页表只映射 0xA7100000 起的 3 MB，BootShim 多拷就会踩空）。

布局（image_base = ABL 选择的内核地址，text_offset=0）：

    0x000000  BootShim (padded to 0x100)
    0x000100  SILICIUM_UEFI.fd       (3 MB, BootShim 拷到 0xA7100000)
    0x300100  padding 0xF00
    0x301000  PISTA_PAYLOAD_FD.fd    (13 MB, 原地不动)
    ...       末尾页对齐

BootShim 在跳转前把 0x301000 处的运行地址写进 FD 尾部（+0x2FFFF0），
LinuxLoaderApp 读它来定位载荷 FV。

    python3 tools/pack_boot.py [--out dist/m58_split.img]
"""
import argparse
import struct
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MU = REPO / "Mu-Silicium"
FV_DIR = MU / "Build/pistaPkg/RELEASE_CLANGPDB/FV"
SHIM = MU / "BootShim/BootShim.bin"
MAIN_FD = FV_DIR / "SILICIUM_UEFI.fd"
PAYLOAD_FD = FV_DIR / "PISTA_PAYLOAD_FD.fd"

PAGE = 0x1000
HEADER_SIZE = 1584
SHIM_OFFSET_IN_IMAGE = 0x0
FD_OFFSET = 0x100           # shim 用 .balign 256 对齐到 0x100（见 BootShim.S）
PAYLOAD_OFFSET = 0x301000   # 必须与 BootShim 里的 0x300F00(+_Payload) 一致
MAIN_FV_SIZE = 0x300000
PAD = PAYLOAD_OFFSET - (FD_OFFSET + MAIN_FV_SIZE)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPO / "dist/m58_split.img"))
    ap.add_argument("--dtb", default="", help="可选：尾部再追加一个 DTB（默认不加，DTB 在载荷卷里）")
    args = ap.parse_args()

    for f in (SHIM, MAIN_FD, PAYLOAD_FD):
        if not f.is_file():
            sys.exit(f"! 缺少 {f}（先跑构建）")

    shim = SHIM.read_bytes()
    main_fd = MAIN_FD.read_bytes()
    payload = PAYLOAD_FD.read_bytes()

    if len(main_fd) != MAIN_FV_SIZE:
        sys.exit(f"! 主 FD 必须是 0x{MAIN_FV_SIZE:x} 字节，实际 0x{len(main_fd):x}")
    if len(shim) > FD_OFFSET:
        sys.exit(f"! BootShim 太大（{len(shim)} > 0x{FD_OFFSET:x}）")
    if PAD < 0:
        sys.exit("! 负载偏移小于主 FD 末尾")

    body = bytearray()
    body += shim.ljust(FD_OFFSET, b"\x00")
    body += main_fd
    body += b"\xff" * PAD
    body += payload
    if args.dtb:
        dtb = Path(args.dtb).read_bytes()
        body += b"\x00" * ((PAGE - len(body) % PAGE) % PAGE)
        body += dtb
    body += b"\x00" * ((PAGE - len(body) % PAGE) % PAGE)

    header = bytearray(PAGE)
    header[0:8] = b"ANDROID!"
    struct.pack_into("<4I", header, 8, len(body), 0, 0, HEADER_SIZE)
    struct.pack_into("<I", header, 40, 4)          # header_version = 4
    cmdline = b""                                   # 内核命令行由 DTB/LoadOptions 给
    header[44:44 + len(cmdline)] = cmdline

    out = Path(args.out)
    out.write_bytes(bytes(header) + bytes(body))
    print(f"boot image : {out}  {out.stat().st_size} bytes")
    print(f"  kernel   : {len(body)} bytes (shim {len(shim)} + FD 0x{MAIN_FV_SIZE:x} "
          f"+ pad 0x{PAD:x} + payload {len(payload)})")
    print(f"  对照原厂 : kernel_size 37001728 → {'更小 ✓' if len(body) < 37001728 else '更大 ✗'}")
    print(f"  text_offset 由 BootShim 头决定（0）")


if __name__ == "__main__":
    main()
