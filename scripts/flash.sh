#!/usr/bin/env bash
# 刷写 / 临时启动 / 回滚 pista 的 UEFI 镜像。
#   ./scripts/flash.sh test            # fastboot boot：不改分区，重启即回 Android
#   ./scripts/flash.sh flash  IMG      # 写入当前 slot 的 boot
#   ./scripts/flash.sh restore IMG     # 写回原厂 boot
#   ./scripts/flash.sh status          # 查看 slot / 解锁状态
set -euo pipefail

CMD=${1:-status}
IMG=${2:-}
SLOT=$(fastboot getvar current-slot 2>&1 | awk -F': ' '/current-slot/{print $2}')

case "$CMD" in
  status)
    fastboot getvar unlocked 2>&1 | tail -1
    fastboot getvar current-slot 2>&1 | tail -1
    fastboot getvar product 2>&1 | tail -1
    ;;
  test)
    [ -n "$IMG" ] || { echo "用法: $0 test <boot.img>"; exit 1; }
    fastboot boot "$IMG"
    ;;
  flash)
    [ -n "$IMG" ] || { echo "用法: $0 flash <boot.img>"; exit 1; }
    echo "[!] 即将写入 boot_$SLOT，10 秒内 Ctrl-C 取消"
    sleep 10
    fastboot flash "boot_$SLOT" "$IMG"
    fastboot reboot
    ;;
  restore)
    [ -n "$IMG" ] || { echo "用法: $0 restore <stock-boot.img>"; exit 1; }
    fastboot flash "boot_$SLOT" "$IMG"
    fastboot reboot
    ;;
  *)
    echo "未知命令: $CMD"; exit 1
    ;;
esac
