#!/usr/bin/env bash
# 测试后收集设备日志（pstore / dmesg / iomem / 属性），用于定位卡在哪一级。
# 用法: ./scripts/collect_logs.sh [输出目录]
set -uo pipefail
OUT=${1:-"$(cd "$(dirname "$0")/.." && pwd)/logs/$(date +%Y%m%d-%H%M%S)"}
mkdir -p "$OUT"

echo "[*] 输出到 $OUT"
adb wait-for-device

adb shell getprop > "$OUT/getprop.txt" 2>/dev/null || true
adb shell cat /proc/cmdline > "$OUT/cmdline.txt" 2>/dev/null || true
adb shell dmesg > "$OUT/dmesg.txt" 2>/dev/null || true

# root 才有权限的部分
adb root >/dev/null 2>&1 || true
adb shell "su -c 'cat /proc/iomem'" > "$OUT/iomem.txt" 2>/dev/null || true
adb shell "su -c 'ls -l /sys/fs/pstore'" > "$OUT/pstore_list.txt" 2>/dev/null || true
adb shell "su -c 'cat /sys/fs/pstore/*'" > "$OUT/pstore.txt" 2>/dev/null || true
adb shell "su -c 'cat /proc/last_kmsg'" > "$OUT/last_kmsg.txt" 2>/dev/null || true

echo "[+] 完成:"
ls -la "$OUT"
echo
echo "重点看："
echo "  pstore.txt      上一次异常重启的内核日志（判断卡在哪个 DXE/PIL）"
echo "  iomem.txt       校准 MemoryMapLib 的 DMA/reserved 区间"
echo "  dmesg.txt       正常启动后 UEFI 交接给内核的记录"
