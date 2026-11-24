#!/usr/bin/env bash
# 一键"刷写测试"：先验证原厂 boot 能回滚并开机，再刷入 UEFI 变体，观察 90 秒，
# 失败自动回滚原厂 boot。
#
# 用法: ./scripts/flash_test.sh [variant.img]
#   默认 variant = dist/Mu-pista.img
set -uo pipefail
HERE=$(cd "$(dirname "$0")/.." && pwd)
IMG=${1:-"$HERE/dist/Mu-pista.img"}
STOCK="$HERE/dist/stock/boot.img"
LOG="$HERE/logs/flashtest-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$LOG"
SLOT=$(fastboot getvar current-slot 2>&1 | awk -F': *' '/current-slot/{print $2}')
[ -n "$SLOT" ] || SLOT=a

log() { echo "[$(date +%T)] $*" | tee -a "$LOG/run.txt"; }

wait_state() {  # wait_state android|fastboot <seconds>
  local want=$1 secs=$2 i s
  for i in $(seq 1 "$secs"); do
    if [ "$want" = android ]; then
      adb devices 2>/dev/null | grep -qE "device$" && { echo android; return 0; }
    else
      fastboot devices 2>/dev/null | grep -q . && { echo fastboot; return 0; }
    fi
    sleep 1
  done
  echo timeout
  return 1
}

log "设备: $(fastboot getvar product 2>&1 | tail -1)"
log "解锁: $(fastboot getvar unlocked 2>&1 | tail -1)"
log "槽位: $SLOT"
log "变体: $IMG"

log "== 1. 基线：刷回原厂 boot 并确认能开机（同时验证回滚通道）"
fastboot flash "boot_$SLOT" "$STOCK" 2>&1 | tee -a "$LOG/run.txt" | tail -2
fastboot reboot >/dev/null 2>&1
st=$(wait_state android 180)
log "基线启动结果: $st"
if [ "$st" != android ]; then
  log "!! 原厂 boot 都进不了系统，先停在这里：检查 slot / vbmeta / 数据线"
  exit 2
fi
sleep 5

log "== 2. 刷入 UEFI"
adb reboot bootloader >/dev/null 2>&1
st=$(wait_state fastboot 90)
log "回到 fastboot: $st"
[ "$st" = fastboot ] || { log "!! 进不了 fastboot，停止"; exit 3; }

fastboot flash "boot_$SLOT" "$IMG" 2>&1 | tee -a "$LOG/run.txt" | tail -2
fastboot reboot >/dev/null 2>&1
sleep 8

log "== 3. 观察 90 秒：android=回落系统（失败）；fastboot=停在 BL（启动失败/被拒）"
for i in $(seq 1 90); do
  if adb devices 2>/dev/null | grep -qE "device$"; then
    log "结果: android（UEFI 没起来，系统自己回来了）"; result=android; break
  fi
  if fastboot devices 2>/dev/null | grep -q .; then
    sleep 6
    if fastboot devices 2>/dev/null | grep -q .; then
      log "结果: fastboot（停在 BL，UEFI 未接管）"; result=fastboot; break
    fi
  fi
  sleep 1
done
result=${result:-timeout}
log "最终: $result"

log "== 4. 回滚原厂 boot 并开机"
if [ "$result" != android ]; then
  fastboot flash "boot_$SLOT" "$STOCK" 2>&1 | tail -2 | tee -a "$LOG/run.txt"
  fastboot reboot >/dev/null 2>&1
  st=$(wait_state android 180)
  log "回滚后启动: $st"
fi

log "完成，日志: $LOG/run.txt"
case "$result" in
  android)  log "判定：镜像被接受但 UEFI 没跑起来 → 试 dist/alt/Mu-pista-nogzip.img" ;;
  fastboot) log "判定：镜像被拒或极早期崩溃 → 试 dist/alt/Mu-pista-nogzip.img，再不行试 nohdr" ;;
  *)        log "判定：设备 90 秒无响应 → 长按电源 10 秒，再抓日志" ;;
esac
