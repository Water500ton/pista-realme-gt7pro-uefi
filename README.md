# realme GT7 Pro (`pista` / RMX5010) Mu-Silicium UEFI

基于 [Project-Silicium/Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) 移植到 **realme GT7 Pro（`pista` / RMX5010，骁龙 8 至尊版 SM8750 / Pakala）** 的 EDK2/Mu UEFI 固件，支持**单槽免切槽直启原机 Android**（VAB 设备安全，不写 UFS、不切 A/B 槽位）以及 UEFI Boot Manager / UEFI Shell / Mass Storage / ESP Linux。

> **免责声明**：本仓库**不包含**任何个人或原厂 Android `boot.img` / `vendor_boot.img` / `init_boot.img`。请使用你自己设备当前活动槽位提取的分区镜像，通过打包脚本生成适配你设备的镜像。

## 实机已验证功能

- 显示输出（SimpleFb 1264×2780，Project Silicium Logo & UEFI 菜单）
- 硬件按键（音量上/下移动、电源键确认，`ButtonsDxe` + Qualcomm `DiskIoDxe`/`PartitionDxe` + `OplusProject`）
- PMIC / SPMI / Clock / TrustZone / UFS 块设备与分区枚举 / USB / Mass Storage
- 内置 UEFI Shell（`Shell>`）
- **单槽免切槽 Android 直启**（`AndroidBoot.efi`）：保留原厂 ABL 准备好的完整 FDT（全部内存、DTBO、`bootargs`）与 `initrd`（`vendor_boot` + `init_boot` + `bootconfig`），未压缩内核原地校验直跳，已实机验证 `fastboot boot` 与 `fastboot flash boot_a` 冷启动直进桌面

---

## 快速上手：打包带安卓引导的版本（无需编译 UEFI）

仓库内已附带预编译的基础 UEFI 镜像 [`dist/Mu-pista.img`](dist/Mu-pista.img)（仅 4.55 MB，不含任何安卓内核）。只需三步即可生成属于你设备的单文件 UEFI + Android 镜像：

### 1. 安装宿主机依赖

需要 `python3`、`avbtool`、`openssl`、`fastboot`：

```bash
# Arch Linux
sudo pacman -S python android-tools openssl

# Debian / Ubuntu
sudo apt install python3 avbtool openssl android-tools-fastboot
```

### 2. 放入你自己的安卓引导镜像

从你手机**当前活动槽位**提取以下镜像，放到仓库的 [`android_boot/`](android_boot/README.md) 目录（支持带 `_a` / `_b` 后缀）：

- `android_boot/boot.img`（或 `boot_a.img` / `boot_b.img`）—— **必需**
- `android_boot/vendor_boot.img`（或 `vendor_boot_a.img` / `vendor_boot_b.img`）—— **推荐**（同时解包 ESP 启动素材）
- `android_boot/init_boot.img`（或 `init_boot_a.img` / `init_boot_b.img`）—— **推荐**（同时解包 ESP 启动素材）

> 提示：请先妥善备份你的原厂 `boot.img`，随时可通过 `fastboot flash boot_a <原厂boot.img>` 回退。

### 3. 运行一键打包脚本

```bash
./scripts/pack_android.sh
```

脚本会自动完成：
1. 读取基础 UEFI 镜像 `dist/Mu-pista.img` 和你的未压缩 Android 内核，按 `PISTAKRN`（含 CRC32）格式嵌入；
2. 生成干净的 Android boot v4 头（`ramdisk_size=0, signature_size=0`）；
3. 自动继承你原 `boot.img` 的分区大小（96 MB）与 AVB 属性，用 `avbtool add_hash_footer` 写入完整的 `AVB0` + `AVBf` footer（确保冷启动刷入后不会被旧分区尾部残留的 `AVBf` 拦截进 fastboot）；
4. 如果同时提供了 `vendor_boot.img` 和 `init_boot.img`，会同步解包 ESP 启动素材到 `dist/esp_linux/`；
5. 运行 `tools/check_image.py` 校验最终产物 `dist/Mu-pista-android.img`。

---

## 刷入与开机操作

> **VAB 设备注意**：**不要切换 A/B 槽位**，只操作当前活动槽位。

```bash
# 1) 先临时启动验证（不写分区，零风险）
fastboot boot dist/Mu-pista-android.img

# 2) 确认 UEFI 菜单与 Android 均能正常启动后，再刷入当前活动槽位
fastboot getvar current-slot
fastboot flash boot_a dist/Mu-pista-android.img   # 若当前槽位为 b，请改为 boot_b
fastboot reboot
```

### 开机按键说明
- **什么都不按**：显示 Silicium Logo 5 秒后自动引导 **`Android`** 进入原机系统。
- **按音量上**：进入 UEFI Boot Manager 菜单（`Android` / `ESP Linux` / `UEFI Shell` / `Mass Storage`），音量上下选择、电源键确认。

---

## 从源码重新编译基础 UEFI（可选）

如果你修改了 `overlay/` 里的 UEFI 代码或驱动配置，可以重新编译 `dist/Mu-pista.img`：

```bash
python3 tools/patch_drivers.py     # 对 9 个 Qualcomm/OPLUS 驱动打 Silicium 补丁
python3 tools/verify_overlay.py    # overlay 静态检查
./scripts/build.sh RELEASE         # 自动克隆 Mu-Silicium、叠加 overlay 并编译 dist/Mu-pista.img
```

再运行 `./scripts/pack_android.sh` 重新打包即可。

---

## 目录结构

```text
android_boot/           用户放置自己设备的 boot.img / vendor_boot.img / init_boot.img（*.img 已 gitignore）
dist/Mu-pista.img       预编译基础 Mu-Silicium UEFI 镜像（4.55 MB，不含安卓内核）
overlay/                pistaPkg 平台包、BootShim、AndroidBoot.efi、驱动二进制与补丁
scripts/
  pack_android.sh       一键打包带安卓引导的 96 MB Mu-pista-android.img
  build.sh              从源码重新编译基础 Mu-pista.img
  flash.sh              fastboot 临时启动 / 刷写 / 回滚辅助脚本
tools/
  pack_android_uefi.py  将基础 UEFI + 未压缩 Android 内核 + AVB footer 打包为单文件镜像
  unpack_esp_boot.py    从 boot + vendor_boot + init_boot 解包 ESP Linux 素材
  patch_drivers.py      9 个 SM8750 Silicium 驱动二进制补丁工具
  verify_overlay.py     overlay 静态校验工具
  check_image.py        boot v4 / BootShim / FVMAIN / PISTAKRN / AVB 离线结构校验
docs/                   硬件事实、移植设计与排坑记录
```

更多技术细节见 [`HANDOFF.md`](HANDOFF.md) 与 [`FLASH_AND_TEST.md`](FLASH_AND_TEST.md)。
