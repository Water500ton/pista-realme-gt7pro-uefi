#!/usr/bin/env bash
# 从全量 OTA zip 提取移植所需镜像：payload.bin → 关键分区 → DTB / DTBO。
# 用法: ./scripts/ota_extract.sh ~/Downloads/17.0.112.zip
set -euo pipefail

ZIP=${1:?"用法: $0 <ota.zip>"}
HERE=$(cd "$(dirname "$0")/.." && pwd)
VENV="$HERE/.venv"
OTA="$HERE/ota"

mkdir -p "$OTA"
echo "[*] 解出 payload.bin（文件很大，耐心等）"
unzip -o -q "$ZIP" payload.bin payload_properties.txt -d "$OTA"

if [ ! -x "$VENV/bin/python" ]; then
  python3 -m venv "$VENV"
fi
"$VENV/bin/pip" install -q payload_dumper

echo "[*] 提取分区"
"$VENV/bin/python" -m payload_dumper.dumper "$OTA/payload.bin" \
  --out "$OTA/images" \
  --partitions boot,init_boot,vendor_boot,dtbo,uefi,uefisecapp,vbmeta,vbmeta_system,vbmeta_vendor,abl,xbl,pvmfw

echo "[*] 基座 DTB（vendor_boot 内 13 个）"
mkdir -p "$OTA/dtb"
python3 "$HERE/tools/dtb_scan.py" "$OTA/images/vendor_boot.img" --extract "$OTA/dtb" --all

echo "[*] DTBO overlay"
python3 "$HERE/tools/dtbo_extract.py" "$OTA/images/dtbo.img" "$OTA/dtbo"

echo "[+] 完成：$OTA/images 与 $OTA/dtb、$OTA/dtbo"
