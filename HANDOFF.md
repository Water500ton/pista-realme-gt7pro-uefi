# realme GT7 Pro (`pista` / RMX5010) Mu-Silicium UEFI 开发文档

> **最终屏显诊断候选（2026-12-01）**：`dist/Mu-pista.img` 含 `PistaDtbExtProbe`，启动时屏显 15 秒，只读显示 `DTB extension HOB: ABSENT/PRESENT`、size/address（不解引用），随后自动继续；不会启动 ADSP/发送 GLINK/写 PMIC。构建成功、63 项回归通过、FVMAIN 108 FFS，SHA-256 `66be5630be95fa075570c9e69594f4245b8c4dcb20b9cb3025afcb0dde341852`。请临时启动拍下探针页，以确认 XBL HOB 是否可见。详情见 [17 · 原厂UEFI逆向结论](docs/17-原厂UEFI逆向结论.md)。

本文档记录 **realme GT7 Pro（`pista` / RMX5010，Snapdragon 8 Elite / SM8750 / Pakala）** 上 **Mu-Silicium EDK2/Mu UEFI** 的移植架构、核心补丁、启动链路、构建校验与双系统引导方案。

---

## 1. 整体架构与启动流程

本 UEFI 采用**单槽免切槽**设计（VAB 设备安全，不写 UFS、不切换 A/B 槽位），打包在 `boot_a`（或 `boot_b`）中由高通 ABL 直接引导：

1. **高通 ABL 阶段**：ABL 校验 `boot_a` 的 `AVB0` + `AVBf` footer，将原厂 **FDT**（`0xB689C000`，约 1.5 MB）与 **initrd**（`0xB6A9D000..0xB7FFEAB4`，约 21.4 MB，含 `vendor_boot` + `init_boot` + `bootconfig`）加载到内存后，把内嵌的 Mu-Silicium UEFI 当作内核启动。
2. **`BootShim.S` 阶段**：检测 ABL FDT 是否位于 UEFI 映射的 `Kernel` `Reserv` 区间（`0xA8000000..0xB8000000`）内；命中时**零拷贝原地保留** FDT 与 `initrd`，避免覆盖 `initrd` 尾部数据。
3. **UEFI DXE 初始化**：按 `APRIORI.inc` 与 `DXE.inc` 加载高通/OPLUS 驱动（`SimpleFb` 1264×2780 显示、PMIC、SPMI、Clock、TrustZone、UFS、USB、`DiskIoDxe`/`PartitionDxe`、`OplusProject`、`ButtonsDxe`），屏幕点亮并显示 Silicium Logo。
4. **BDS 启动选择（5 秒倒计时）**：
   - **无按键**：5 秒后自动执行默认启动项 **`Android`**。
   - **按音量上**：进入 UEFI Boot Manager 菜单（音量上下选择、电源键确认）：
     - **`Android`**：`AndroidBoot.efi` 读取 3 MB FD 之后 `PISTAKRN`（`mode=raw` + CRC32）内嵌的未压缩 ARM64 内核，校验 CRC32 后避开 FDT/`initrd` 区域加载，执行 `ExitBootServices`、`ScmExitBootServicesHandler`、关中断、刷清 Cache、关 MMU，按 ARM64 Linux 启动协议（`x0 = ABL FDT`、`x1..x3 = 0`）直跳内核。
     - **`ESP Linux`**：从 `recovery_b`（100 MiB 4K-native FAT16 ESP）加载 Mainline Linux 7.3.6（`Image.efi` + `pista.dtb` + `cmdline.txt`），引导本地 `userdata`（如 Ubuntu 26.04）或 Wi-Fi 7 iSCSI 根文件系统。
     - **`UEFI Shell`**：交互式终端（启动参数附加 `-nostartup -nomap`，避免 145 个 UFS `BLK` 设备枚举刷屏卡死）。
     - **`Mass Storage`**：USB 大容量存储模式。

---

## 2. 已解决的核心技术问题

### 2.1 高通 / OPLUS 二进制驱动补丁（`tools/patch_drivers.py`）
为适配 Mu-Silicium SM8750 环境，对 9 个原厂 DXE 驱动进行了最小化二进制补丁：
- `PmicDxe`（5 处）、`SPMI`（1 处）、`ClockDxe`（1 处）、`TzDxeLA`（1 处）
- `UFSDxe`（6 处 + `.extra`）
- `ButtonsDxe`（1 处：将电源键映射为回车 `0x0D`，支持菜单确认）
- `QcomChargerDxeLA`（5 处）、`UsbConfigDxe`（1 处）、`UsbMsdDxe`（1 处）

### 2.2 硬件按键修复（`KeypadDP=Not Found`）
- **根因**：`OplusProject.efi` 依赖高通私有分区协议 GUID（`gEfiPartitionTypeGuid` / `gEfiPartitionRecordGuid`）读取 `ocdt` 分区；EDK2 标准 `PartitionDxe` 缺少这两个协议，导致 `OplusProject` 初始化失败并连带使 `ButtonsDxe` 中止。
- **修复**：在 `overlay/Platforms/Realme/pistaPkg/Include/APRIORI.inc` 与 `DXE.inc` 中换回高通原厂 `DiskIoDxe` 与 `PartitionDxe`。

### 2.3 冷启动 `boot_a` AVB 校验修复
- **根因**：直接用旧分区镜像或残缺 footer 刷入 `boot_a` 时，尾部残留的 `AVBf` 元数据会导致 `avb_slot_verify` 报 `ERROR_INVALID_METADATA` 并退回 fastboot。
- **修复**：`tools/pack_android_uefi.py` 生成干净的 Android boot v4 头（`ramdisk_size=0, signature_size=0`），并调用 `avbtool add_hash_footer` 补齐 96 MB 完整分区大小与有效 `AVB0` + `AVBf` footer。

---

## 3. 目录结构与关键文件

```text
overlay/
  Platforms/Realme/pistaPkg/
    Application/AndroidBoot/       # 单槽直启原机 Android (PISTAKRN + JumpAArch64.S)
    Application/LinuxLoaderApp/    # 内嵌 Linux 内核加载器
    Drivers/AutoBootLinuxDxe/      # BDS 自动引导项注册 (Boot00A0)
    Library/PlatformBootManagerLib/# Boot Manager 菜单、按键与 Shell (-nostartup -nomap)
    Include/{APRIORI,DXE,RAW}.inc  # 驱动加载顺序与高通 DiskIo/Partition 集成
    pista.dsc / pista.fdf          # 平台构建与固件卷定义
tools/
  patch_drivers.py                 # 9 个高通/OPLUS 驱动补丁与校验
  verify_overlay.py                # overlay 静态完整性检查
  pack_android_uefi.py             # PISTAKRN + boot v4 + AVB footer 打包
  check_image.py                   # 最终镜像结构与边界校验
scripts/
  build.sh                         # 编译基础 UEFI 镜像 dist/Mu-pista.img
  pack_android.sh                  # 一键生成 96 MB dist/Mu-pista-android.img
```

---

## 4. 源码构建与校验流程

### 4.1 重新编译基础 UEFI（`dist/Mu-pista.img`）
```bash
python3 tools/patch_drivers.py --check
python3 tools/verify_overlay.py
./scripts/build.sh RELEASE
python3 tools/check_image.py --img dist/Mu-pista.img
```

### 4.2 打包带原机 Android 引导的完整镜像（`dist/Mu-pista-android.img`）
将当前活动槽位提取的 `boot.img`、`vendor_boot.img`、`init_boot.img` 放入 `android_boot/` 后执行：
```bash
./scripts/pack_android.sh
```

### 4.3 刷写与测试（VAB 安全规范）
- **严禁切换 A/B 槽位**，始终只操作当前活动槽位（通过 `fastboot getvar current-slot` 确认）。
- 先用 `fastboot boot dist/Mu-pista-android.img` 临时启动验证，确认 UEFI 菜单与原机 Android 均正常后，再执行 `fastboot flash boot_a dist/Mu-pista-android.img`。

---

## 5. Mainline Linux 引导配置（`recovery_b` ESP）

- `recovery_b` 分区（`104,857,600` 字节 / 100 MiB）格式化为 **UFS 4K 原生扇区（4096 B/sector）FAT16 ESP**（由 `out/pista-realme-gt7pro-linux/boot/pack_esp_fat16.py` 生成）。
- 分区内放置 `/boot/Image.efi`、`/boot/pista.dtb` 与 `/boot/cmdline.txt`：
  - **本地 `userdata` 模式**（如 Ubuntu 26.04）：`cmdline.txt` 指定 `root=PARTLABEL=userdata rw rootwait`。
  - **Wi-Fi 7 iSCSI 模式**：加载带 `init` 的 `initrd.img` 挂载远端 iSCSI 根文件系统。

---

## 6. Windows on ARM 启动路径（2026-11-30 新增）

- **ACPI**：`PistaAcpi` 应用在 `Windows (ACPI)` 入口运行时构建并安装最小 ACPI 表（RSDP/RSDT/XSDT/FADT/MADT/GTDT/DSDT），随后启动 `\EFI\Microsoft\Boot\bootmgfw.efi`。
  Android 与 ESP Linux 仍走设备树，不受影响。详见 [`docs/11-ACPI与Windows.md`](docs/11-ACPI与Windows.md)。
- **USB 主机 5V（2026-11-30 更新）**：已按原厂 `otg_boost_src=0` 的 PMIC/ADSP 路径实现 Windows 入口按需 OTG 驱动，含 AP/CC 初始化、通知门控、500mA 初测限流、ACK/电压验证与失败清理；**已编译和离线验证，尚未真机验证供电**。实现与测试方法见 [`docs/13-OTG实现与验证.md`](docs/13-OTG实现与验证.md)。
  原交接中“GPIO 后还需猜一个 PMIC OTG_EN”的推断已撤回；原厂源码与 UEFI ABI 证据见 [`docs/re/04-原厂OTG路径与GLINK契约.md`](docs/re/04-原厂OTG路径与GLINK契约.md)、[`docs/re/05-UEFI-SPMI与GLINK协议.md`](docs/re/05-UEFI-SPMI与GLINK协议.md)。
- 表生成/校验：`python3 tools/build_acpi.py --check`、`python3 -m unittest discover -s tests`、`python3 tools/verify_overlay.py`。
