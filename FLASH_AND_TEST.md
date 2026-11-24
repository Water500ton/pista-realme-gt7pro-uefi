# Pista UEFI · 打包、刷机与测试指南

## 1. 生成你自己的 `Mu-pista-android.img`

将从你手机**当前活动槽位**提取的镜像放入 `android_boot/` 目录（支持 `boot_a.img` / `boot_b.img` 等带槽位后缀的命名）：

- `android_boot/boot.img`（必需）
- `android_boot/vendor_boot.img`（推荐）
- `android_boot/init_boot.img`（推荐）

运行一键打包脚本：

```bash
./scripts/pack_android.sh
```

完成后将生成并自动校验 `dist/Mu-pista-android.img`（96 MB，含完整 AVB hash footer；如提供了三件套，同时生成 `dist/esp_linux/`）。

## 2. 宿主机离线校验

```bash
python3 tools/patch_drivers.py --check
python3 tools/verify_overlay.py
python3 tools/check_image.py --img dist/Mu-pista.img
python3 tools/check_image.py --img dist/Mu-pista-android.img
```

## 3. 临时启动测试（零风险，不写分区）

```bash
fastboot boot dist/Mu-pista-android.img
```

- **不按键**：5 秒 Project Silicium Logo 后自动进入原机 Android。
- **按音量上**：进入 UEFI Boot Manager 菜单，可用音量上/下选择、电源键确认：
  - `Android`：单槽直启内嵌 Android 内核
  - `ESP Linux`：从 ESP 分区引导 Linux/EFI
  - `UEFI Shell`：进入 `Shell>`（可运行 `map -r` 查看 UFS/USB 设备）
  - `Mass Storage`：USB 大容量存储模式

## 4. 单槽刷入（VAB 设备切勿切槽）

确认临时启动的 UEFI 菜单和 Android 均正常后，再刷入当前活动槽位：

```bash
fastboot getvar current-slot
fastboot flash boot_a dist/Mu-pista-android.img   # 若当前槽位为 b，改为 boot_b
fastboot reboot
```

## 5. 回退原厂

随时可刷回你备份的原厂 `boot.img`：

```bash
fastboot flash boot_a android_boot/boot.img
fastboot reboot
```
