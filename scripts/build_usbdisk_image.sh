#!/usr/bin/env bash
set -euo pipefail

# Build a 64 GiB sparse GPT virtual disk image on the Linux PC for zero-flash
# USB-C booting via tools/pista_usb_disk_server.py + UEFI PistaUsbBlk + Windows pista_usb_disk.sys.
#
# Layout (512-byte sectors, total 134,217,728 sectors = 64 GiB):
#   Partition 1 (LBA 2048..2099199,     1 GiB): FAT32 EFI System Partition (WinPE Desktop + bootmgfw.efi)
#   Partition 2 (LBA 2099200..134215679, ~63 GiB): NTFS Microsoft Basic Data (Win11_ARM64 target)

WIN_DIR="/home/Water500t/windows/win11-arm64"
SRC_EXT="$WIN_DIR/extracted_desktop"
OUT_IMG="$WIN_DIR/win11_usbdisk.img"
TMP_ESP="/tmp/pista_usbdisk_esp.img"
TMP_NTFS="/tmp/pista_usbdisk_ntfs.img"

if [[ ! -f "$SRC_EXT/efi/microsoft/boot/bootmgfw.efi" || ! -f "$SRC_EXT/sources/boot.wim" ]]; then
    echo "ERROR: $SRC_EXT missing WinPE artifacts. Run scripts/build_winpe_desktop.sh first."
    exit 1
fi

trap 'rm -f "$TMP_ESP" "$TMP_NTFS"' EXIT

echo "[1/4] Creating 64 GiB sparse GPT image ($OUT_IMG)..."
rm -f "$OUT_IMG" "$TMP_ESP" "$TMP_NTFS"
truncate -s 64G "$OUT_IMG"
sfdisk "$OUT_IMG" <<'EOF'
label: gpt
unit: sectors

start=2048, size=2097152, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, name="WinESP"
start=2099200, size=132116480, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name="Win11_C"
EOF

echo "[2/4] Formatting 1 GiB FAT32 ESP and populating WinPE Desktop..."
truncate -s 1G "$TMP_ESP"
mkfs.vfat -F 32 -S 512 -n WINESP "$TMP_ESP" >/dev/null
mcopy -s -i "$TMP_ESP" "$SRC_EXT"/* ::/

echo "[3/4] Formatting 63 GiB sparse NTFS partition (Win11_ARM64)..."
truncate -s $((132116480 * 512)) "$TMP_NTFS"
mkfs.ntfs -F -Q -s 512 -H 255 -S 63 -p 2099200 -L Win11_ARM64 "$TMP_NTFS" >/dev/null

echo "[4/4] Writing partitions into $OUT_IMG (preserving sparsity)..."
dd if="$TMP_ESP"  of="$OUT_IMG" bs=1M seek=1    conv=notrunc,sparse status=none
dd if="$TMP_NTFS" of="$OUT_IMG" bs=1M seek=1025 conv=notrunc,sparse status=none

echo "Done! Virtual disk summary:"
ls -lh "$OUT_IMG"
du -h "$OUT_IMG"
sfdisk -l "$OUT_IMG"
