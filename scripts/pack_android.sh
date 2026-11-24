#!/usr/bin/env bash
# 一键打包 realme GT7 Pro (pista) 免切槽 UEFI + Android 引导镜像。
#
# 使用方法：
#   1. 将你手机当前活动槽位提取的以下镜像放入 android_boot/ 目录：
#        - boot.img        (或 boot_a.img / boot_b.img)        [必需]
#        - vendor_boot.img (或 vendor_boot_a.img / vendor_boot_b.img) [推荐]
#        - init_boot.img   (或 init_boot_a.img / init_boot_b.img)     [推荐]
#   2. 运行：
#        ./scripts/pack_android.sh [输入目录，默认 android_boot]
#   3. 产物输出到：
#        - dist/Mu-pista-android.img  (含未压缩内核与完整 96 MB AVB footer)
#        - dist/esp_linux/            (若提供了 vendor_boot + init_boot，同步解包 ESP 素材)
set -euo pipefail

HERE=$(cd "$(dirname "$0")/.." && pwd)
IN_DIR=${1:-"$HERE/android_boot"}
UEFI_IMG=${UEFI_IMG:-"$HERE/dist/Mu-pista.img"}
OUT_IMG=${OUT_IMG:-"$HERE/dist/Mu-pista-android.img"}
OUT_ESP=${OUT_ESP:-"$HERE/dist/esp_linux"}

find_img() {
  local base="$1"
  shift
  for name in "$@"; do
    if [ -f "$base/$name" ]; then
      printf '%s\n' "$base/$name"
      return 0
    fi
  done
  return 1
}

# 1) 检查宿主机依赖
for bin in python3 avbtool openssl; do
  if ! command -v "$bin" >/dev/null 2>&1; then
    echo "! 缺少必要工具: $bin" >&2
    echo "  Arch Linux 可安装: sudo pacman -S python android-tools openssl" >&2
    echo "  Debian/Ubuntu 可安装: sudo apt install python3 avbtool openssl (或 android-sdk-libsparse-utils)" >&2
    exit 1
  fi
done

# 2) 检查基础 UEFI 镜像
if [ ! -f "$UEFI_IMG" ]; then
  if [ -f "$HERE/Mu-Silicium/Mu-pista.img" ]; then
    UEFI_IMG="$HERE/Mu-Silicium/Mu-pista.img"
  else
    echo "! 未找到基础 UEFI 镜像: $UEFI_IMG" >&2
    echo "  请先运行 ./scripts/build.sh RELEASE 编译基础 UEFI 镜像。" >&2
    exit 1
  fi
fi

# 3) 检查 android_boot/ 输入镜像
if [ ! -d "$IN_DIR" ]; then
  echo "! 输入目录不存在: $IN_DIR" >&2
  exit 1
fi

BOOT_IMG=$(find_img "$IN_DIR" boot.img boot_a.img boot_b.img) || {
  echo "! 在 $IN_DIR 中未找到 boot.img（也支持 boot_a.img / boot_b.img）" >&2
  echo "  请将从手机提取的 boot.img、vendor_boot.img、init_boot.img 放入 $IN_DIR 后重试。" >&2
  exit 1
}
VENDOR_BOOT_IMG=$(find_img "$IN_DIR" vendor_boot.img vendor_boot_a.img vendor_boot_b.img || true)
INIT_BOOT_IMG=$(find_img "$IN_DIR" init_boot.img init_boot_a.img init_boot_b.img || true)

echo "[*] 基础 UEFI 镜像 : $UEFI_IMG"
echo "[*] boot 镜像      : $BOOT_IMG"
echo "[*] vendor_boot    : ${VENDOR_BOOT_IMG:-<未提供，跳过 ESP 解包>}"
echo "[*] init_boot      : ${INIT_BOOT_IMG:-<未提供，跳过 ESP 解包>}"
echo

# 4) 若提供了 vendor_boot + init_boot，校验格式并同步解包 ESP 素材
if [ -n "$VENDOR_BOOT_IMG" ] && [ -n "$INIT_BOOT_IMG" ]; then
  echo "[*] 解包 ESP Linux 启动素材 -> $OUT_ESP"
  python3 "$HERE/tools/unpack_esp_boot.py" \
    --boot "$BOOT_IMG" \
    --init-boot "$INIT_BOOT_IMG" \
    --vendor-boot "$VENDOR_BOOT_IMG" \
    --out "$OUT_ESP"
  echo
elif [ -n "$VENDOR_BOOT_IMG" ] || [ -n "$INIT_BOOT_IMG" ]; then
  echo "[!] 注意：仅提供了 vendor_boot 或 init_boot 其中之一，已跳过 ESP 解包（不影响 Mu-pista-android.img 打包）。"
  echo
fi

# 5) 打包免切槽 UEFI + Android 单文件镜像（不压缩内核 + 完整 AVB hash footer）
echo "[*] 打包免切槽 UEFI + Android 镜像 -> $OUT_IMG"
python3 "$HERE/tools/pack_android_uefi.py" \
  --uefi-img "$UEFI_IMG" \
  --android-boot "$BOOT_IMG" \
  --out "$OUT_IMG"
echo

# 6) 离线结构校验
echo "[*] 校验输出镜像"
python3 "$HERE/tools/check_image.py" --img "$OUT_IMG"
echo

SHA=$(sha256sum "$OUT_IMG" | awk '{print $1}')
echo "============================================================"
echo "[+] 打包完成: $OUT_IMG"
echo "    SHA-256 : $SHA"
echo
echo "建议测试与刷入顺序（VAB 设备切勿切槽，只刷当前活动槽位）："
echo "  1. 先临时启动验证（不写分区，零风险）："
echo "       fastboot boot $OUT_IMG"
echo "     - 不按键：5 秒后自动进入 Android"
echo "     - 按音量上：进入 UEFI Boot Manager 菜单"
echo "  2. 确认正常后再刷入当前活动槽位（请保留原厂 boot.img 备份）："
echo "       fastboot getvar current-slot"
echo "       fastboot flash boot_a $OUT_IMG   # 若当前槽位为 b，改为 boot_b"
echo "       fastboot reboot"
echo "============================================================"
