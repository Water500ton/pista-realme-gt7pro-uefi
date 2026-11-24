# Pista UEFI 移植 · 技术总结与当前状态

## 已解决的关键问题（实机全部验证通过）

1. **9 个 Qualcomm/OPLUS 驱动的 Silicium SM8750 补丁（`tools/patch_drivers.py`）**：
   - `PmicDxe`（5 处）、`SPMI`（1 处）、`ClockDxe`（1 处）、`TzDxeLA`（1 处）、`UFSDxe`（6 处 + `.extra`）、`ButtonsDxe`（1 处，电源键映射为回车 `0x0D`）、`QcomChargerDxeLA`（5 处）、`UsbConfigDxe`（1 处）、`UsbMsdDxe`（1 处）。
2. **硬件按键修复（`KeypadDP=Not Found`）**：
   - 根因：`OplusProject.efi` 通过高通私有 GUID（`gEfiPartitionTypeGuid` / `gEfiPartitionRecordGuid`）读取 `ocdt` 分区；EDK2 标准 `PartitionDxe` 缺少这两个协议导致 `OplusProject` 初始化失败，进而 `ButtonsDxe` 中止。
   - 修复：在 `APRIORI.inc` 与 `DXE.inc` 中换回高通原厂 `DiskIoDxe` 与 `PartitionDxe`。
3. **UEFI Shell 正常交互**：
   - `PlatformBootManager.c` 启动 `UEFI Shell` 时附加 `-nostartup -nomap`，避免 145 个 UFS `BLK` 设备刷屏卡死。
4. **单槽免切槽直启 Android（`BootShim.S` + `AndroidBoot.efi` + `JumpAArch64.S`）**：
   - **BootShim 原地保留 ABL FDT 与内嵌未压缩内核**：实机测得 ABL 将原厂 FDT 放在 `0xB689C000`（`~1.5 MB`）、`initrd` 放在 `0xB6A9D000..0xB7FFEAB4`（`~21.4 MB`），均已在 UEFI 映射的 `Kernel` `Reserv` 区间 `0xA8000000..0xB8000000` 内。`BootShim.S` 检测 FDT 在此区间内时零拷贝原地保留，彻底避免踩坏 `initrd` 尾部（`init_boot` + `#BOOTCONFIG`）。
   - **未压缩内核原地校验直跳**：`pack_android_uefi.py` 以 `PISTAKRN` 头（`mode=raw` + CRC32）将未压缩 ARM64 Android 内核直接附在 3 MB FD 之后；`AndroidBoot.efi` 校验 CRC32 后避开 FDT/`initrd` 加载，依次执行 `ExitBootServices`、`ScmExitBootServicesHandler`、关中断、刷清 Cache、关 MMU，并按 ARM64 Linux 启动协议（`x0 = ABL FDT`、`x1..x3 = 0`）直接跳入内核。
5. **冷启动刷入 `boot_a` 完整 AVB footer 修复**：
   - 生成干净的 boot v4 头（`ramdisk_size=0, signature_size=0`），并用 `avbtool add_hash_footer` 补齐 96 MB 完整分区镜像与有效 `AVB0` + `AVBf`（覆盖旧分区尾部的残留 `AVBf`，避免 `avb_slot_verify` 报 `ERROR_INVALID_METADATA` 打回 fastboot）。

## 产物与打包流程

- **基础 UEFI 镜像（已内置在仓库）**：`dist/Mu-pista.img`（`4.55 MB`，不含任何个人安卓内核）。
- **用户自行打包带安卓引导的版本**：将自己设备的 `boot.img`、`vendor_boot.img`、`init_boot.img` 放入 `android_boot/`，执行 `./scripts/pack_android.sh` 生成 `dist/Mu-pista-android.img`（`96 MB`）。

## 源码复现与校验

```bash
python3 tools/patch_drivers.py --check
python3 tools/verify_overlay.py
./scripts/build.sh RELEASE
python3 tools/check_image.py --img dist/Mu-pista.img
```
