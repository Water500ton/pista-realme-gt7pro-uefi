#!/usr/bin/env bash
# 从真机提取移植所需的原始资料（需要 root / adb root）。
# 用法: ./scripts/pull_device.sh [输出目录]
set -euo pipefail

OUT=${1:-"$(pwd)/device_dump"}
mkdir -p "$OUT"

adb wait-for-device
adb root >/dev/null 2>&1 || true
sleep 1

echo "[*] 基本信息"
{
  adb shell getprop ro.product.device
  adb shell getprop ro.product.model
  adb shell getprop ro.boot.hardware
  adb shell getprop ro.boot.project_name
  adb shell getprop ro.boot.hwlevel
  adb shell getprop ro.boot.verifiedbootstate
  adb shell getprop ro.boot.slot_suffix
  adb shell cat /proc/cmdline
} | tee "$OUT/basic.txt"

echo "[*] 运行时 FDT（UEFI 用的就是这一份）"
adb shell "su -c 'dd if=/sys/firmware/fdt of=/data/local/tmp/fdt.dtb'"
adb pull /data/local/tmp/fdt.dtb "$OUT/fdt.dtb"

echo "[*] 分区表与 bootloader 镜像"
adb shell "su -c 'ls -l /dev/block/by-name/'" | tee "$OUT/by-name.txt"
for part in uefi uefisecapp boot dtbo vbmeta pvmfw xbl abl; do
  if adb shell "su -c 'test -e /dev/block/by-name/$part'"; then
    echo "    - $part"
    adb shell "su -c 'dd if=/dev/block/by-name/$part of=/data/local/tmp/$part.img'"
    adb pull "/data/local/tmp/$part.img" "$OUT/$part.img" || true
  fi
done

echo "[*] 内存图 / 内核日志（校准 MemoryMapLib 用）"
adb shell "su -c 'cat /proc/iomem'" > "$OUT/iomem.txt" || true
adb shell "su -c 'dmesg'" > "$OUT/dmesg.txt" || true
adb shell "su -c 'cat /proc/device-tree/model'" > "$OUT/dt-model.txt" || true

echo "[*] 面板信息"
adb shell "su -c 'dmesg | grep -i -E \"panel|AB849|dsi\"'" > "$OUT/panel.txt" || true

echo "[+] 完成，输出在 $OUT"
