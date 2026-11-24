#!/usr/bin/env python3
"""临时改 FDF/TOML 尺寸与压缩方式，构建一个变体镜像到 dist/test/<tag>.img。

用途：真机上二分定位 ABL 的容量/格式限制，不用手改仓库文件。

    python3 tools/build_variant.py --tag t1 --payload-fv 0x800000 --compression none --payload dummy
    python3 tools/build_variant.py --tag t2 --payload-fv 0x2800000 --compression none --payload dummy

参数：
    --fd-size        整块 FD 大小（默认 MAIN 0x300000 + payload）
    --payload-fv     FV.PISTA_PAYLOAD 的大小
    --compression    none | gzip（写进 Resources/Configs/pista.toml）
    --payload        real（out/boot/Image）| dummy（填充字节，只验证 ABL 能不能搬运）

结束时会还原 overlay 下的 fdf/toml，并把真实负载同步回 Payload/。
"""
import argparse
import lzma
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
MU = REPO / "Mu-Silicium"
PKG = REPO / "overlay/Platforms/Realme/pistaPkg"
FDF = PKG / "pista.fdf"
TOML = REPO / "overlay/Resources/Configs/pista.toml"
PAYLOAD = PKG / "Payload"
DIST = REPO / "dist/test"


def patch_sizes(fd_size, payload_fv):
    main_fv = 0x300000
    text = FDF.read_text()
    text = re.sub(r"DEFINE MAIN_FV_SIZE\s*=\s*0x[0-9A-Fa-f]+",
                  f"DEFINE MAIN_FV_SIZE    = 0x{main_fv:08x}", text)
    text = re.sub(r"DEFINE PAYLOAD_FV_SIZE\s*=\s*0x[0-9A-Fa-f]+",
                  f"DEFINE PAYLOAD_FV_SIZE = 0x{payload_fv:08x}", text)
    FDF.write_text(text)

    toml = TOML.read_text()
    toml = re.sub(r"^(size\s*=\s*)0x[0-9A-Fa-f]+", rf"\g<1>0x{fd_size:x}", toml, flags=re.M)
    TOML.write_text(toml)


DSC = PKG / "pista.dsc"
DXE = PKG / "Include/DXE.inc"


def patch_payload_switch(enabled: bool):
    dsc = DSC.read_text()
    dsc = re.sub(r"USE_KERNEL_PAYLOAD\s*=\s*\d",
                 f"USE_KERNEL_PAYLOAD             = {1 if enabled else 0}", dsc)
    DSC.write_text(dsc)


def patch_app_modules(enabled: bool):
    """去掉 LinuxLoaderApp / AutoBootLinuxDxe（诊断"是不是它们挂的"）。"""
    inc = DXE.read_text()
    lines = [ln for ln in inc.splitlines()
             if not (("LinuxLoaderApp.inf" in ln or "AutoBootLinuxDxe.inf" in ln) and not enabled)]
    DXE.write_text("\n".join(lines) + "\n")


def patch_compression(mode):
    toml = TOML.read_text()
    toml = re.sub(r'kernel_compression\s*=\s*"\w+"',
                  f'kernel_compression = "{mode}"', toml)
    TOML.write_text(toml)


def write_payload(kind, payload_fv):
    PAYLOAD.mkdir(parents=True, exist_ok=True)
    if kind == "real":
        subprocess.run([sys.executable, str(REPO / "tools/sync_payload.py")], check=True)
        return

    # dummy：拿一个合法的小 PE 当"内核"。Mu 的 post-build PE 校验会解析这个文件，
    # 所以不能用纯字节填充；我们要测的只是 FD 体积，应用会拒绝它并打印诊断。
    candidates = [
        MU / "Build/pistaPkg/RELEASE_CLANGPDB/AARCH64/pistaPkg/Application/LinuxLoaderApp/LinuxLoaderApp/OUTPUT/LinuxLoaderApp.efi",
        MU / "Build/pistaPkg/RELEASE_CLANGPDB/AARCH64/pistaPkg/Application/PistaMini/PistaMini/OUTPUT/PistaMini.efi",
    ]
    pe = next((c for c in candidates if c.is_file()), None)
    if pe is None:
        sys.exit("! 找不到可用的占位 PE（先完整构建一次）")
    # FDF 现在引用的是 linux-kernel.lzma：把占位 PE 包成合法 LZMA 流，
    # 这样应用会"解压成功但 arm64 校验失败"，能干净地只测 FD 体积这一维。
    raw = pe.read_bytes()
    packed = bytearray(lzma.compress(raw, format=lzma.FORMAT_ALONE, preset=6))
    packed[5:13] = len(raw).to_bytes(8, "little")
    (PAYLOAD / "linux-kernel.lzma").write_bytes(bytes(packed))
    for stale in ("linux-kernel.bin",):
        f = PAYLOAD / stale
        if f.exists():
            f.unlink()
    dtb_src = PKG / "FdtBlob/sm8750-realme-pista.dtb"
    shutil.copyfile(dtb_src, PAYLOAD / "linux-dtb.bin")
    print(f"  dummy kernel: {pe.name} ({pe.stat().st_size} bytes)")


def build(tag):
    rsync = subprocess.run(["rsync", "-a", f"{REPO}/overlay/", f"{MU}/"])
    if rsync.returncode:
        sys.exit("rsync 失败")

    log = REPO / f"build_{tag}.log"
    with open(log, "w") as f:
        r = subprocess.run([str(MU / ".venv/bin/python"), "build_uefi.py", "-d", "pista", "-r", "RELEASE"],
                           cwd=MU, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.exit(f"! 构建失败，看 {log}")

    img = MU / "Mu-pista.img"
    if not img.is_file():
        sys.exit("! 没有 Mu-pista.img")

    DIST.mkdir(parents=True, exist_ok=True)
    out = DIST / f"{tag}.img"
    shutil.copyfile(img, out)
    print(f"+ {out}  ({out.stat().st_size} bytes)")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tag", required=True)
    ap.add_argument("--payload-fv", default="0x2800000")
    ap.add_argument("--fd-size", default=None)
    ap.add_argument("--compression", default="none", choices=["none", "gzip"])
    ap.add_argument("--payload", default="real", choices=["real", "dummy"])
    ap.add_argument("--no-payload", action="store_true", help="不编 FV.PISTA_PAYLOAD（FD 只留 3 MB 主固件）")
    ap.add_argument("--no-app", action="store_true", help="去掉 LinuxLoaderApp / AutoBootLinuxDxe")
    ap.add_argument("--keep", action="store_true", help="构建后不还原 fdf/toml")
    args = ap.parse_args()

    payload_fv = int(args.payload_fv, 16)
    fd_size = int(args.fd_size, 16) if args.fd_size else 0x300000 + payload_fv

    backup = {p: p.read_text() for p in (FDF, TOML, DSC, DXE)}
    try:
        if args.no_payload:
            payload_fv = 0
            fd_size = 0x300000
        patch_sizes(fd_size, payload_fv or 0x1000)
        patch_payload_switch(not args.no_payload)
        patch_app_modules(not args.no_app)
        patch_compression(args.compression)
        if not args.no_payload:
            write_payload(args.payload, payload_fv)
        print(f"[{args.tag}] FD=0x{fd_size:x} payload=0x{payload_fv:x} "
              f"compression={args.compression} payload_kind={args.payload}")
        build(args.tag)
    finally:
        if not args.keep:
            for p, text in backup.items():
                p.write_text(text)
            subprocess.run([sys.executable, str(REPO / "tools/sync_payload.py")],
                           check=False, stdout=subprocess.DEVNULL)


if __name__ == "__main__":
    main()
