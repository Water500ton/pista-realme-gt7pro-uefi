#!/usr/bin/env bash
# 记录一次 fastboot boot 的完整行为，用于判断是"镜像被拒绝"还是"启动后回落"。
# 用法: ./scripts/diagnose_boot.sh [boot.img]
set -uo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-"$HERE/dist/Mu-pista.img"}
OUT="$HERE/logs/diag-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$OUT"

echo "[*] 输出目录: $OUT"
echo "[*] 当前 fastboot 设备:"
fastboot devices | tee "$OUT/devices_before.txt"

echo "[*] getvar 关键项"
for v in unlocked current-slot product version-bootloader is-userspace; do
  printf '%-18s ' "$v"
  fastboot getvar "$v" 2>&1 | head -1 | tee -a "$OUT/getvar.txt"
done
fastboot getvar all > "$OUT/getvar_all.txt" 2>&1 || true

echo
echo "[*] 发送 fastboot boot（90 秒超时），请同时盯手机屏幕"
timeout 90 fastboot boot "$IMG" 2>&1 | tee "$OUT/boot_attempt.txt"
echo "fastboot 返回码: ${PIPESTATUS[0]}" | tee -a "$OUT/boot_attempt.txt"

echo
echo "[*] 之后 60 秒内设备状态（1 秒采样）"
for i in $(seq 1 60); do
  if fastboot devices 2>/dev/null | grep -q .; then
    s=fastboot
  elif adb devices 2>/dev/null | grep -qE "device$"; then
    s=android
  else
    s=gone
  fi
  echo "$(date +%T) $s" | tee -a "$OUT/timeline.txt"
  [ "$s" = "android" ] && break
  sleep 1
done

echo
echo "[*] 尝试取 pstore / 上次内核日志"
adb wait-for-device 2>/dev/null || true
if adb devices | grep -qE "device$"; then
  adb root >/dev/null 2>&1 || true
  adb shell "su -c 'ls -l /sys/fs/pstore'" > "$OUT/pstore_list.txt" 2>/dev/null || true
  adb shell "su -c 'cat /sys/fs/pstore/*'" > "$OUT/pstore.txt" 2>/dev/null || true
  adb shell "su -c 'cat /proc/last_kmsg'" > "$OUT/last_kmsg.txt" 2>/dev/null || true
  adb shell getprop > "$OUT/getprop.txt" 2>/dev/null || true
fi

echo
echo "================ 判定提示 ================"
if grep -qi "FAILED\|unknown command\|not allowed" "$OUT/boot_attempt.txt"; then
  echo "A) fastboot boot 被拒绝（这条命令在 OPLUS ABL 上可能根本不可用）"
  echo "   → 改走刷写: ./scripts/flash.sh flash $IMG"
elif grep -q "Booting" "$OUT/boot_attempt.txt"; then
  if tail -5 "$OUT/timeline.txt" | grep -q fastboot; then
    echo "B) 镜像被接受了，但设备又回到 fastboot → UEFI 极早期崩溃/被 ABL 判定启动失败"
    echo "   → 试 dist/alt/ 里的变体（无 gzip / 无 kernel header），并抓 pstore"
  elif tail -5 "$OUT/timeline.txt" | grep -q android; then
    echo "C) 回到了 Android → 触发的是启动失败回退，查看 $OUT/pstore.txt"
  fi
else
  echo "D) 没看到 Booting/FAILED，检查数据线、驱动、fastboot 版本"
fi
echo "=========================================="
