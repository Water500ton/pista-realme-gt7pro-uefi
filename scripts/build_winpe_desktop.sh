#!/usr/bin/env bash
set -euo pipefail

# Build a bootable Windows 11 ARM64 WinPE Desktop image for realme GT7 Pro (pista)
# with pista_ufs.sys, pista_touch.sys, and pista_desktop.exe pre-injected,
# Authenticode test-signed, and BCD testsigning/nointegritychecks enabled.

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WIN_DIR="/home/Water500t/windows/win11-arm64"
SRC_EXT="$WIN_DIR/extracted"
DST_EXT="$WIN_DIR/extracted_desktop"
RAW_IMG="$WIN_DIR/winpe_desktop_userdata.img"
SPARSE_IMG="$WIN_DIR/winpe_desktop_userdata_sparse.img"
CERT_DIR="$ROOT/win-drivers/build/certs"
DRV_OUT="$ROOT/dist/win-drivers"

for tool in wimupdate hivexregedit openssl mkfs.vfat mcopy img2simg; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: missing required tool '$tool'."
        echo "Please install on Arch Linux: sudo pacman -S --needed wimlib hivex sbsigntools"
        exit 1
    fi
done

SIGNER="none"
if command -v sbsign >/dev/null 2>&1; then
    SIGNER="sbsign"
elif command -v osslsigncode >/dev/null 2>&1; then
    SIGNER="osslsigncode"
fi

echo "[1/6] Generating self-signed Authenticode test certificate..."
mkdir -p "$CERT_DIR"
if [[ ! -f "$CERT_DIR/pista_test.crt" ]]; then
    openssl req -x509 -newkey rsa:2048 -nodes \
        -keyout "$CERT_DIR/pista_test.key" \
        -out "$CERT_DIR/pista_test.crt" \
        -days 3650 \
        -subj "/CN=Realme Pista Open Source Test Signing" \
        -addext "extendedKeyUsage=codeSigning" >/dev/null 2>&1
fi

echo "[2/6] Test-signing pista_ufs.sys, pista_touch.sys, pista_usb_disk.sys, and pista_gpu.sys (signer: $SIGNER)..."
SIGN_DIR="$ROOT/win-drivers/build/signed"
mkdir -p "$SIGN_DIR/ufs" "$SIGN_DIR/touch" "$SIGN_DIR/usbdisk" "$SIGN_DIR/gpu"
for pair in "ufs:pista_ufs" "touch:pista_touch" "usbdisk:pista_usb_disk" "gpu:pista_gpu"; do
    sub="${pair%%:*}"
    name="${pair##*:}"
    rm -f "$SIGN_DIR/$sub/$name.sys"
    if [[ "$SIGNER" == "sbsign" ]]; then
        sbsign --key "$CERT_DIR/pista_test.key" \
               --cert "$CERT_DIR/pista_test.crt" \
               --output "$SIGN_DIR/$sub/$name.sys" \
               "$DRV_OUT/$sub/$name.sys" >/dev/null
    elif [[ "$SIGNER" == "osslsigncode" ]]; then
        openssl pkcs12 -export \
            -inkey "$CERT_DIR/pista_test.key" \
            -in "$CERT_DIR/pista_test.crt" \
            -out "$CERT_DIR/pista_test.pfx" \
            -passout pass:pista
        osslsigncode sign \
            -pkcs12 "$CERT_DIR/pista_test.pfx" \
            -pass pista \
            -n "realme GT7 Pro $name" \
            -h sha256 \
            -in "$DRV_OUT/$sub/$name.sys" \
            -out "$SIGN_DIR/$sub/$name.sys" >/dev/null
    else
        echo "  (warning: no PE signer found; copying unsigned $name.sys for nointegritychecks mode)"
        cp "$DRV_OUT/$sub/$name.sys" "$SIGN_DIR/$sub/$name.sys"
    fi
    cp "$DRV_OUT/$sub/$name.inf" "$SIGN_DIR/$sub/"
done

echo "[3/6] Staging WinPE directory tree ($DST_EXT)..."
rm -rf "$DST_EXT"
cp -a "$SRC_EXT" "$DST_EXT"

echo "[4/6] Injecting drivers + offline SYSTEM hive registration + pista_desktop.exe into boot.wim..."
WIM="$DST_EXT/sources/boot.wim"
HIVE_TMP="$ROOT/win-drivers/build/hive_tmp"
mkdir -p "$HIVE_TMP"

cat > "$HIVE_TMP/pista_drivers.reg" <<'EOF'
Windows Registry Editor Version 5.00

[\ControlSet001\Services\pista_ufs]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"Group"="SCSI Miniport"
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,75,00,66,00,73,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Services\pista_ufs\Parameters]
"BusType"=dword:00000013

[\ControlSet001\Services\pista_touch]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,74,00,6f,00,75,00,63,00,68,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Services\pista_usb_disk]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"Group"="SCSI Miniport"
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,75,00,73,00,62,00,5f,00,64,00,69,00,73,00,6b,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Services\pista_usb_disk\Parameters]
"BusType"=dword:00000007

[\ControlSet001\Services\pista_gpu]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,67,00,70,00,75,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Enum\ACPI]

[\ControlSet001\Enum\ACPI\PIST0001]

[\ControlSet001\Enum\ACPI\PIST0001\0]
"Service"="pista_ufs"
"ClassGUID"="{4d36e97b-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000

[\ControlSet001\Enum\ACPI\PIST0002]

[\ControlSet001\Enum\ACPI\PIST0002\0]
"Service"="pista_touch"
"ClassGUID"="{745a17a0-74d3-11d0-b6fe-00a0c90f57da}"
"ConfigFlags"=dword:00000000

[\ControlSet001\Enum\ACPI\PIST0003]

[\ControlSet001\Enum\ACPI\PIST0003\0]
"Service"="pista_usb_disk"
"ClassGUID"="{4d36e97b-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000

[\ControlSet001\Enum\ACPI\PIST0004]

[\ControlSet001\Enum\ACPI\PIST0004\0]
"Service"="pista_gpu"
"ClassGUID"="{4d36e97d-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000
EOF

for idx in 1 2; do
    rm -f "$HIVE_TMP/SYSTEM"
    wimextract "$WIM" "$idx" "/Windows/System32/config/SYSTEM" --dest-dir="$HIVE_TMP" --no-acls >/dev/null
    hivexregedit --merge "$HIVE_TMP/SYSTEM" "$HIVE_TMP/pista_drivers.reg"
    WIM_FW_LINE=""
    if [[ -d "$ROOT/firmware/gpu" ]]; then
        WIM_FW_LINE="add \"$ROOT/firmware/gpu\" \"/Windows/System32/drivers/pista_fw\""
    fi
    wimupdate "$WIM" "$idx" <<EOF
add "$SIGN_DIR/ufs/pista_ufs.sys" "/Windows/System32/drivers/pista_ufs.sys"
add "$SIGN_DIR/touch/pista_touch.sys" "/Windows/System32/drivers/pista_touch.sys"
add "$SIGN_DIR/usbdisk/pista_usb_disk.sys" "/Windows/System32/drivers/pista_usb_disk.sys"
add "$SIGN_DIR/gpu/pista_gpu.sys" "/Windows/System32/drivers/pista_gpu.sys"
$WIM_FW_LINE
add "$HIVE_TMP/SYSTEM" "/Windows/System32/config/SYSTEM"
add "$SIGN_DIR/ufs" "/pista_drivers/ufs"
add "$SIGN_DIR/touch" "/pista_drivers/touch"
add "$SIGN_DIR/usbdisk" "/pista_drivers/usbdisk"
add "$SIGN_DIR/gpu" "/pista_drivers/gpu"
add "$CERT_DIR/pista_test.crt" "/pista_drivers/pista_test.crt"
add "$DRV_OUT/gpu/pista_gpu_probe.exe" "/Windows/System32/pista_gpu_probe.exe"
add "$DRV_OUT/pe-desktop/pista_desktop.exe" "/Windows/System32/pista_desktop.exe"
add "$ROOT/win-drivers/pe-desktop/pista_boot.cmd" "/Windows/System32/pista_boot.cmd"
add "$ROOT/win-drivers/pe-desktop/winpeshl.ini" "/Windows/System32/winpeshl.ini"
EOF
done

echo "[5/6] Enabling testsigning (16000049) & nointegritychecks (16000048) in BCD..."
BCD="$DST_EXT/efi/microsoft/boot/bcd"
# Find the OSLoader object GUID (BCD Type 0x10200003) dynamically from the BCD hive
LOADER_GUID="$(hivexregedit --export "$BCD" 'Objects' | grep -B 2 'dword:10200003' | grep -oE '\{[0-9a-fA-F-]{36}\}' | head -n 1)"
if [[ -z "$LOADER_GUID" ]]; then
    echo "ERROR: could not find OSLoader (10200003) object GUID in BCD"
    exit 1
fi
echo "  Target BCD OSLoader GUID: $LOADER_GUID"
cat > /tmp/pista_bcd_patch.reg <<EOF
Windows Registry Editor Version 5.00

[\\Objects\\$LOADER_GUID\\Elements\\16000049]
"Element"=hex(3):01

[\\Objects\\$LOADER_GUID\\Elements\\16000048]
"Element"=hex(3):01
EOF
hivexregedit --merge "$BCD" /tmp/pista_bcd_patch.reg
rm -f /tmp/pista_bcd_patch.reg

echo "[6/6] Packing FAT32 + Android Sparse image ($SPARSE_IMG)..."
rm -f "$RAW_IMG" "$SPARSE_IMG"
truncate -s 800M "$RAW_IMG"
mkfs.vfat -F 32 -n "PISTA_PE" "$RAW_IMG" >/dev/null
mcopy -i "$RAW_IMG" -s "$DST_EXT"/* ::/
img2simg "$RAW_IMG" "$SPARSE_IMG" 4096

ls -lh "$RAW_IMG" "$SPARSE_IMG"
echo "Done! Flash with:"
echo "  fastboot flash -S 256M userdata $SPARSE_IMG"
echo "  fastboot boot $ROOT/dist/Mu-pista.img"
