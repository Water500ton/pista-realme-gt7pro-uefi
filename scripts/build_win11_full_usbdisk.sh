#!/usr/bin/env bash
set -euo pipefail

# Build a complete, bootable 64 GiB sparse GPT Windows 11 Pro ARM64 (26300)
# virtual disk image on the Linux PC for ZERO-FLASH USB-C booting on realme GT7 Pro.
#
# Output: /home/Water500t/windows/win11-arm64/win11_full_usbdisk.img
# (Keeps win11_usbdisk.img WinPE untouched as fallback.)

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WIN_DIR="/home/Water500t/windows/win11-arm64"
WIM="$WIN_DIR/install.wim"
WIM_INDEX=3 # Windows 11 Pro (zh-CN ARM64 26300)
OUT_IMG="$WIN_DIR/win11_full_usbdisk.img"
STAGE="$WIN_DIR/.win11_full_stage"
TMP_ESP="$STAGE/esp.img"
TMP_NTFS="$STAGE/ntfs.img"
SIGN_DIR="$ROOT/win-drivers/build/signed"
CERT_FILE="$ROOT/win-drivers/build/certs/pista_test.crt"
BCD_TEMPLATE="$WIN_DIR/extracted/efi/microsoft/boot/bcd"

# Deterministic GPT UUIDs (must match BCD 11000001 / 21000001!)
DISK_UUID="11223344-5566-7788-99AA-BBCCDDEEFF00"
ESP_UUID="11111111-2222-3333-4444-555555555551"
OS_UUID="22222222-3333-4444-5555-666666666662"

ESP_START=2048
ESP_SECTORS=524288          # 256 MiB
OS_START=526336             # 257 MiB
OS_SECTORS=133689344        # ~63.75 GiB (ends at 134,215,679 < 134,217,728 - 33)

for tool in wimapply wimextract mkfs.vfat mkfs.ntfs sfdisk mcopy mmd ntfscp ntfscat hivexregedit python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: missing required tool '$tool'"
        exit 1
    fi
done

if [[ ! -f "$WIM" ]]; then
    echo "ERROR: $WIM not found. Extract sources/install.wim first."
    exit 1
fi
if [[ ! -f "$SIGN_DIR/usbdisk/pista_usb_disk.sys" || ! -f "$SIGN_DIR/touch/pista_touch.sys" ]]; then
    echo "ERROR: signed drivers missing in $SIGN_DIR"
    exit 1
fi

rm -rf "$STAGE"
mkdir -p "$STAGE/efi_files" "$STAGE/hive" "$STAGE/panther"
trap 'rm -rf "$STAGE"' EXIT

echo "[1/7] Creating 63.75 GiB sparse NTFS image and applying Windows 11 Pro ARM64 (Index $WIM_INDEX)..."
truncate -s $((OS_SECTORS * 512)) "$TMP_NTFS"
mkfs.ntfs -F -Q -s 512 -H 255 -S 63 -p "$OS_START" -L Win11_ARM64 "$TMP_NTFS" >/dev/null
wimapply "$WIM" "$WIM_INDEX" "$TMP_NTFS"

echo "[2/7] Extracting EFI boot files from install.wim..."
wimextract "$WIM" "$WIM_INDEX" \
    /Windows/Boot/EFI \
    /Windows/Boot/Fonts \
    /Windows/Boot/Resources \
    --dest-dir="$STAGE/efi_files" --no-acls >/dev/null

echo "[3/7] Injecting Boot-Start pista_usb_disk.sys + pista_touch.sys + pista_ufs.sys + pista_gpu.sys into NTFS image..."
ntfscp "$TMP_NTFS" "$SIGN_DIR/usbdisk/pista_usb_disk.sys" "/Windows/System32/drivers/pista_usb_disk.sys"
ntfscp "$TMP_NTFS" "$SIGN_DIR/touch/pista_touch.sys"      "/Windows/System32/drivers/pista_touch.sys"
ntfscp "$TMP_NTFS" "$SIGN_DIR/ufs/pista_ufs.sys"          "/Windows/System32/drivers/pista_ufs.sys"
ntfscp "$TMP_NTFS" "$SIGN_DIR/gpu/pista_gpu.sys"          "/Windows/System32/drivers/pista_gpu.sys"
ntfscp "$TMP_NTFS" "$ROOT/dist/win-drivers/gpu/pista_gpu_probe.exe" "/Windows/System32/pista_gpu_probe.exe"
if [[ -d "$ROOT/firmware/gpu" ]]; then
    for fw in gen80000_gmu.bin gen80000_sqe.fw gen80000_aqe.fw gen80000_zap.mbn; do
        if [[ -f "$ROOT/firmware/gpu/$fw" ]]; then
            ntfscp "$TMP_NTFS" "$ROOT/firmware/gpu/$fw" "/Windows/System32/drivers/$fw"
        fi
    done
fi

echo "[4/7] Patching offline SYSTEM & SOFTWARE hives (Boot-Start USB disk + Touch + BypassNRO)..."
ntfscat "$TMP_NTFS" "/Windows/System32/config/SYSTEM"   > "$STAGE/hive/SYSTEM"
ntfscat "$TMP_NTFS" "/Windows/System32/config/SOFTWARE" > "$STAGE/hive/SOFTWARE"

cat > "$STAGE/hive/pista_system.reg" <<'EOF'
Windows Registry Editor Version 5.00

[\ControlSet001\Services\pista_usb_disk]
"Type"=dword:00000001
"Start"=dword:00000000
"ErrorControl"=dword:00000001
"Group"="SCSI Miniport"
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,75,00,73,00,62,00,5f,00,64,00,69,00,73,00,6b,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Services\pista_usb_disk\Parameters]
"BusType"=dword:00000001

[\ControlSet001\Services\pista_usb_disk\Parameters\PnpInterface]
"5"=dword:00000001
"17"=dword:00000001

[\ControlSet001\Control\CriticalDeviceDatabase]

[\ControlSet001\Control\CriticalDeviceDatabase\ACPI#PIST0003]
"Service"="pista_usb_disk"
"ClassGUID"="{4d36e97b-e325-11ce-bfc1-08002be10318}"

[\ControlSet001\Enum]

[\ControlSet001\Enum\ACPI]

[\ControlSet001\Enum\ACPI\PIST0003]

[\ControlSet001\Enum\ACPI\PIST0003\0]
"Service"="pista_usb_disk"
"ClassGUID"="{4d36e97b-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000
"HardwareID"=hex(7):41,00,43,00,50,00,49,00,5c,00,50,00,49,00,53,00,54,00,30,00,30,00,30,00,33,00,00,00,00,00

[\ControlSet001\Services\pista_touch]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,74,00,6f,00,75,00,63,00,68,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Enum\ACPI\PIST0002]

[\ControlSet001\Enum\ACPI\PIST0002\0]
"Service"="pista_touch"
"ClassGUID"="{745a17a0-74d3-11d0-b6fe-00a0c90f57da}"
"ConfigFlags"=dword:00000000
"HardwareID"=hex(7):41,00,43,00,50,00,49,00,5c,00,50,00,49,00,53,00,54,00,30,00,30,00,30,00,32,00,00,00,00,00

[\ControlSet001\Services\pista_ufs]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"Group"="SCSI Miniport"
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,75,00,66,00,73,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Services\pista_ufs\Parameters]
"BusType"=dword:00000013

[\ControlSet001\Enum\ACPI\PIST0001]

[\ControlSet001\Enum\ACPI\PIST0001\0]
"Service"="pista_ufs"
"ClassGUID"="{4d36e97b-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000
"HardwareID"=hex(7):41,00,43,00,50,00,49,00,5c,00,50,00,49,00,53,00,54,00,30,00,30,00,30,00,31,00,00,00,00,00

[\ControlSet001\Services\pista_gpu]
"Type"=dword:00000001
"Start"=dword:00000003
"ErrorControl"=dword:00000001
"ImagePath"=hex(2):53,00,79,00,73,00,74,00,65,00,6d,00,33,00,32,00,5c,00,64,00,72,00,69,00,76,00,65,00,72,00,73,00,5c,00,70,00,69,00,73,00,74,00,61,00,5f,00,67,00,70,00,75,00,2e,00,73,00,79,00,73,00,00,00

[\ControlSet001\Enum\ACPI\PIST0004]

[\ControlSet001\Enum\ACPI\PIST0004\0]
"Service"="pista_gpu"
"ClassGUID"="{4d36e97d-e325-11ce-bfc1-08002be10318}"
"ConfigFlags"=dword:00000000
"HardwareID"=hex(7):41,00,43,00,50,00,49,00,5c,00,50,00,49,00,53,00,54,00,30,00,30,00,30,00,34,00,00,00,00,00
EOF

cat > "$STAGE/hive/pista_software.reg" <<'EOF'
Windows Registry Editor Version 5.00

[\Microsoft]

[\Microsoft\Windows]

[\Microsoft\Windows\CurrentVersion]

[\Microsoft\Windows\CurrentVersion\OOBE]
"BypassNRO"=dword:00000001

[\Policies]

[\Policies\Microsoft]

[\Policies\Microsoft\Windows]

[\Policies\Microsoft\Windows\OOBE]
"DisablePrivacyExperience"=dword:00000001
EOF

hivexregedit --merge "$STAGE/hive/SYSTEM"   "$STAGE/hive/pista_system.reg"
hivexregedit --merge "$STAGE/hive/SOFTWARE" "$STAGE/hive/pista_software.reg"

ntfscp "$TMP_NTFS" "$STAGE/hive/SYSTEM"   "/Windows/System32/config/SYSTEM"
ntfscp "$TMP_NTFS" "$STAGE/hive/SOFTWARE" "/Windows/System32/config/SOFTWARE"

# Drop unattend.xml so OOBE creates local admin "Pista" and goes straight to desktop
# without needing Wi-Fi or a hardware keyboard.
python3 - "$STAGE/panther/unattend.xml" <<'PYEOF'
import sys
xml = """<?xml version="1.0" encoding="utf-8"?>
<unattend xmlns="urn:schemas-microsoft-com:unattend">
  <settings pass="specialize">
    <component name="Microsoft-Windows-Deployment" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS" xmlns:wcm="http://schemas.microsoft.com/WMIConfig/2002/State">
      <RunSynchronous>
        <RunSynchronousCommand wcm:action="add">
          <Order>1</Order>
          <Path>reg add HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\OOBE /v BypassNRO /t REG_DWORD /d 1 /f</Path>
        </RunSynchronousCommand>
      </RunSynchronous>
    </component>
  </settings>
  <settings pass="oobeSystem">
    <component name="Microsoft-Windows-International-Core" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS">
      <InputLocale>zh-CN</InputLocale>
      <SystemLocale>zh-CN</SystemLocale>
      <UILanguage>zh-CN</UILanguage>
      <UserLocale>zh-CN</UserLocale>
    </component>
    <component name="Microsoft-Windows-Shell-Setup" processorArchitecture="arm64" publicKeyToken="31bf3856ad364e35" language="neutral" versionScope="nonSxS">
      <OOBE>
        <HideEULAPage>true</HideEULAPage>
        <HideLocalAccountScreen>true</HideLocalAccountScreen>
        <HideOEMRegistrationScreen>true</HideOEMRegistrationScreen>
        <HideOnlineAccountScreens>true</HideOnlineAccountScreens>
        <HideWirelessSetupInOOBE>true</HideWirelessSetupInOOBE>
        <ProtectYourPC>3</ProtectYourPC>
        <SkipMachineOOBE>true</SkipMachineOOBE>
        <SkipUserOOBE>true</SkipUserOOBE>
      </OOBE>
      <UserAccounts>
        <LocalAccounts>
          <LocalAccount>
            <Name>Pista</Name>
            <DisplayName>Pista</DisplayName>
            <Group>Administrators</Group>
            <Password>
              <Value></Value>
              <PlainText>true</PlainText>
            </Password>
          </LocalAccount>
        </LocalAccounts>
      </UserAccounts>
      <AutoLogon>
        <Enabled>true</Enabled>
        <Username>Pista</Username>
        <Password>
          <Value></Value>
          <PlainText>true</PlainText>
        </Password>
        <LogonCount>999999</LogonCount>
      </AutoLogon>
    </component>
  </settings>
</unattend>
"""
with open(sys.argv[1], "wb") as f:
    f.write(xml.replace("\n", "\r\n").encode("utf-8"))
PYEOF
ntfscp "$TMP_NTFS" "$STAGE/panther/unattend.xml" "/Windows/System32/Sysprep/unattend.xml"
ntfscp "$TMP_NTFS" "$STAGE/panther/unattend.xml" "/unattend.xml"

echo "[5/7] Building UEFI BCD targeting GPT Partition 2 (Disk=$DISK_UUID, Part=$OS_UUID)..."
cp "$BCD_TEMPLATE" "$STAGE/BCD"
python3 - "$STAGE/BCD" "$DISK_UUID" "$ESP_UUID" "$OS_UUID" "$STAGE/bcd_patch.reg" <<'PYEOF'
import struct, sys, uuid

bcd_path, disk_uuid_s, esp_uuid_s, part_uuid_s, reg_out = sys.argv[1:6]
disk_bytes = uuid.UUID(disk_uuid_s).bytes_le
esp_bytes  = uuid.UUID(esp_uuid_s).bytes_le
part_bytes = uuid.UUID(part_uuid_s).bytes_le

# Exact 88-byte (0x58) Windows BCD GPT Partition device descriptor:
#   0x00..0x0F (16B): AdditionalOptions GUID = 0
#   0x10..0x13  (4B): DeviceType = 6 (Partition)
#   0x14..0x17  (4B): Flags = 0
#   0x18..0x1B  (4B): Size = 0x48 (72 bytes)
#   0x1C..0x1F  (4B): Pad = 0
#   0x20..0x2F (16B): GPT Partition Unique GUID (mixed-endian)
#   0x30..0x33  (4B): Disk.Type = 0 (HardDisk)
#   0x34..0x37  (4B): PartitionType = 0 (GPT)
#   0x38..0x47 (16B): GPT Disk GUID (mixed-endian)
#   0x48..0x57 (16B): Zero padding
def make_gpt_dev(pbytes: bytes) -> bytes:
    blob = (
        b"\x00" * 16
        + struct.pack("<IIII", 6, 0, 0x48, 0)
        + pbytes
        + struct.pack("<II", 0, 0)
        + disk_bytes
        + b"\x00" * 16
    )
    assert len(blob) == 0x58
    return blob

esp_blob = make_gpt_dev(esp_bytes)
dev_blob = make_gpt_dev(part_bytes)

def hex3(b: bytes) -> str:
    return "hex(3):" + ",".join(f"{x:02x}" for x in b)

def hex1_utf16(s: str) -> str:
    b = (s + "\x00").encode("utf-16-le")
    return "hex(1):" + ",".join(f"{x:02x}" for x in b)

loader = "{7619dcc9-fafe-11d9-b411-000476eba25f}"
bootmgr = "{9dea862c-5cdd-4e70-acc1-f32b344d4795}"

reg = f"""Windows Registry Editor Version 5.00

[\\Description]
"KeyName"={hex1_utf16("BCD00000000")}
"System"=dword:00000001
"TreatAsSystem"=dword:00000001

[\\Objects\\{bootmgr}\\Elements\\11000001]
"Element"={hex3(esp_blob)}

[\\Objects\\{bootmgr}\\Elements\\12000002]
"Element"={hex1_utf16(r"\EFI\Microsoft\Boot\bootmgfw.efi")}

[\\Objects\\{bootmgr}\\Elements\\12000005]
"Element"={hex1_utf16("zh-CN")}

[\\Objects\\{bootmgr}\\Elements\\25000004]
"Element"=hex(3):03,00,00,00,00,00,00,00

[\\Objects\\{loader}\\Elements\\11000001]
"Element"={hex3(dev_blob)}

[\\Objects\\{loader}\\Elements\\21000001]
"Element"={hex3(dev_blob)}

[\\Objects\\{loader}\\Elements\\12000002]
"Element"={hex1_utf16(r"\Windows\System32\winload.efi")}

[\\Objects\\{loader}\\Elements\\22000002]
"Element"={hex1_utf16(r"\Windows")}

[\\Objects\\{loader}\\Elements\\12000004]
"Element"={hex1_utf16("Windows 11 Pro ARM64 (USB-C)")}

[\\Objects\\{loader}\\Elements\\12000005]
"Element"={hex1_utf16("zh-CN")}

[\\Objects\\{loader}\\Elements\\16000048]
"Element"=hex(3):01

[\\Objects\\{loader}\\Elements\\16000049]
"Element"=hex(3):01

[\\Objects\\{loader}\\Elements\\250000c2]
"Element"=hex(3):00,00,00,00,00,00,00,00

[\\Objects\\{loader}\\Elements\\26000010]
"Element"=hex(3):01

[\\Objects\\{loader}\\Elements\\26000022]
"Element"=hex(3):00
"""
with open(reg_out, "w", encoding="utf-8") as f:
    f.write(reg)
PYEOF
hivexregedit --merge "$STAGE/BCD" "$STAGE/bcd_patch.reg"

echo "[6/7] Building 256 MiB FAT32 EFI System Partition..."
truncate -s $((ESP_SECTORS * 512)) "$TMP_ESP"
mkfs.vfat -F 32 -S 512 -n WINESP "$TMP_ESP" >/dev/null
mmd -i "$TMP_ESP" ::/EFI ::/EFI/Microsoft ::/EFI/Microsoft/Boot ::/EFI/Boot
mcopy -s -i "$TMP_ESP" "$STAGE/efi_files/EFI"/* ::/EFI/Microsoft/Boot/
mcopy -s -i "$TMP_ESP" "$STAGE/efi_files/Fonts" ::/EFI/Microsoft/Boot/
mcopy -s -i "$TMP_ESP" "$STAGE/efi_files/Resources" ::/EFI/Microsoft/Boot/
mcopy -o -i "$TMP_ESP" "$STAGE/BCD" ::/EFI/Microsoft/Boot/BCD
mcopy -o -i "$TMP_ESP" "$STAGE/efi_files/EFI/bootmgfw.efi" ::/EFI/Boot/bootaa64.efi

echo "[7/7] Assembling 64 GiB sparse GPT image ($OUT_IMG)..."
rm -f "$OUT_IMG"
truncate -s 64G "$OUT_IMG"
sfdisk "$OUT_IMG" <<EOF
label: gpt
label-id: $DISK_UUID
unit: sectors

start=$ESP_START, size=$ESP_SECTORS, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B, uuid=$ESP_UUID, name="WinESP"
start=$OS_START, size=$OS_SECTORS, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, uuid=$OS_UUID, name="Win11_C"
EOF

dd if="$TMP_ESP"  of="$OUT_IMG" bs=1M seek=1   conv=notrunc,sparse status=none
dd if="$TMP_NTFS" of="$OUT_IMG" bs=1M seek=257 conv=notrunc,sparse status=none

echo "Done! Full Windows 11 Pro ARM64 virtual disk summary:"
ls -lh "$OUT_IMG"
du -h "$OUT_IMG"
sfdisk -l "$OUT_IMG"
