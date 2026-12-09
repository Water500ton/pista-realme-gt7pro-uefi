# 19 · 交接文档：Windows 11 ARM64 内核启动进展与双簇 IRM 补丁

> 更新时间：2026-12-02  
> 目标机型：realme GT7 Pro（`pista` / RMX5010，Snapdragon 8 Elite / SM8750 / Pakala）  
> 工作目录：`/home/Water500t/windows/pista-realme-gt7pro-uefi`  
> 前序交接：[18-交接-WindowsUFS引导与OTG阻塞结论.md](./18-交接-WindowsUFS引导与OTG阻塞结论.md)

---

## 1. 当前结论与已达成的实机里程碑

从 UFS `userdata` 直接引导 Windows 11 ARM64（26300.9457 zh-cn WinPE）已连续打通以下实机节点：

1. **UEFI → Windows Boot Manager**：`PistaAcpi` 自动扫描 UFS 卷（优先含 `bootmgfw.efi` + `sources/boot.wim` 的卷），安装 5 张 ACPI 表并启动 `\EFI\Microsoft\Boot\bootmgfw.efi`。
2. **`bootmgfw.efi` → `winload.efi`**：解决 `0x80000000`（`Hyp_Reserved`）等 XPU 保留区访问异常后，成功加载 668 MiB `boot.wim` RAMDisk 并点亮 Windows 11 Logo（小窗户）。
3. **`winload.efi` → `ExitBootServices()` → `ntoskrnl.exe`**：实机确认打印 `PistaAcpi: === ExitBootServices() REACHED (entering Windows kernel) ===`，证明 UEFI 内存图、ACPI 解析、PE/WIM 加载与交接全部成功。
4. **`ntoskrnl.exe` Phase 0 通过（出现加载白点）**：
   - 发现上游 `PakalaPkg.dsc.inc` 把全部 4 个 KEP（`KernelErrataPatcher`）开关默认置 `0`，导致 `TransferToKernelShellCode` 为空。
   - 打开 Gunyah 勘误补丁后，实机在小窗户下方首次出现 **Windows 11 加载转圈的第一个白点**，证明 `ntoskrnl.exe` 已跑过 Phase 0（HAL、GIC、Arch Timer 初始化通过），仅在刚进 Phase 1 时重启。
5. **最新已构建待测版本（`2026-12-01 22:34`）**：
   - 发现上游 `ErrataPatchesLib` 的 `IRM` shellcode 写死了单簇 `Aff2=0, Aff1=0..7`，与 SM8750 双簇架构（CPU0..5 `Aff2=0`，CPU6..7 `Aff2=1`）冲突。
   - 已在 overlay 中补写 **SM8750 专用双簇 GICv3 `IRM` 补丁** + **DTB 派生 `PPTT` 处理器拓扑表**，最新 [dist/Mu-pista.img](../dist/Mu-pista.img) 已编译并通过全部校验，**等待网友实机验证**。

---

## 2. 本轮已完成的关键改动

### 2.1 内存映射全量封口（`MemoryMapLib.c`）
文件：`overlay/Platforms/Realme/pistaPkg/Library/MemoryMapLib/MemoryMapLib.c`
- 与 `overlay/Resources/DTBs/pista.dts` 全量 `reserved-memory` 交叉核对，**0 重叠、4 KiB 全对齐、100% 覆盖**：
  - 补齐 `Hyp_Reserved`（`0x80000000..0x81960000`）、`RSRV_81A4`、`CPUCP_Scandump`、`RSRV_825A`、`TZ_DSM_Reserved`、`Hyp_Reserved1`、`TZ_Reserved`、`SecVM_Reserved`、`LLCC_LPI_Reserved`。
  - 封口 `AOP`（`0x81C00000..0x81CE4000`）与 `UEFI_Log`（`0x81CE4000..0x81D00000`）之间的 `aop_tme_uefi_merged_region` 缝隙。
  - 将原 `DXE_Heap`（`0xBE360000..0xD8000000`）按 `hwfence-shmem`（`0xD4E23000..0xD5100000`）拆分为 `DXE_Heap` + `Hwfence_Shmem (Reserv)` + `DXE_Heap2`。

### 2.2 ACPI 5 表规范化与 `PPTT` 拓扑表
文件：`tools/build_acpi.py`、`tests/test_acpi.py`、`overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.c`
- 导出表位于 `dist/acpi/`（共 5 张，总计 1689 B，全部校验和为 0）：
  - `FACP`（276 B, rev 6）：`HW_REDUCED_ACPI | LOW_POWER_S0_IDLE_CAPABLE`，`ARM_BOOT_ARCH=0x0001`（PSCI over SMC）。`DSDT` 已按规范移出 `RSDT`/`XSDT`，仅通过 `FADT.Dsdt`/`X_Dsdt` 指向。
  - `APIC`（708 B, rev 5）：8×`GICC`（80 B，含 `PMU=23`、`VGIC=25`、运行时按 `GICR_TYPER` 核对）+ 1×`GICD`（24 B，修正了此前 25 B 长度）。
  - `GTDT`（96 B, rev 2）：4 路 Arch Timer PPI（29/30/27/26，`flags=0x4`）。
  - `PPTT`（256 B, rev 2，新增）：从 `pista.dts` 派生 Package → Cluster 0（CPU0..5, `Aff2=0`）+ Cluster 1（CPU6..7, `Aff2=1`）。
  - `DSDT`（353 B, rev 6）：8×`ACPI0007`（`_UID` 0..7）。
- `PistaAcpi.c` 保留了轻量启动阶段诊断钩子：
  - `PRE-EBS ResetSystem` 钩子（若 `bootmgfw`/`winload` 在 `ExitBootServices` 前主动重启，打印 `Type`/`Status` 并暂停 15 秒）；
  - `EVT_SIGNAL_EXIT_BOOT_SERVICES` 回调（到达 EBS 时还原原生 `gRT->ResetSystem`、重算 CRC32、打印 `ExitBootServices() REACHED` 并停留 2 秒）。

### 2.3 SM8750 专用双簇 KEP 补丁库（`PistaErrataPatchesLib`）
文件：
- `overlay/Platforms/Realme/pistaPkg/Library/PistaErrataPatchesLib/PistaErrataPatchesLib.inf`
- `overlay/Platforms/Realme/pistaPkg/Library/PistaErrataPatchesLib/PistaErrataPatchesLib.c`
- `overlay/Platforms/Realme/pistaPkg/Library/PistaErrataPatchesLib/PistaShellCode.h`
- `overlay/Platforms/Realme/pistaPkg/pista.dsc`（`[LibraryClasses]` 覆写 `ErrataPatchesLib`）

已从本地 `boot.wim`（Image 2）解包 Windows 11 26300 的 `winload.efi` 与 `ntoskrnl.exe` 反汇编实证：
- `winload.efi` 导出名 `winload.sys`，`OslArm64TransferToKernel` 位于 `.text+0x80`（`0x180001080`），调用点 `.text+0x5930`（`bl 0x180001080; mov x2, #0`），与 `KernelErrataPatcherLib` 的 `Germanium` 特征 100% 匹配；含 `1` 处 `mrs actlr_el1`。
- `ntoskrnl.exe` 含 `2` 处 `mrs actlr_el1`、`1` 处 `mrs amcntenset0_el0`、`1` 处 `msr icc_sgi1r_el1, x10`（`0xD518CBAA`，VA `0x1404ab008`）以及 `REALESTATEFUNC` 标记（`0x0009001600090003`，偏移 `0x3cdcf8`）。
- `PistaShellCode.h` 合并总长 **584 B（`0x248`）**，注入到 `mWinloadBase - 0x1C8`（PE 头尾部零填充区，不覆盖任何 PE 头）：
  1. `ACTLR_EL1` 补丁（144 B）
  2. `AMCNTENSET0_EL0` 补丁（112 B）
  3. **SM8750 双簇 GICv3 `IRM` 补丁（328 B，零重定位）**：`IRM=1` 时自动向 Cluster 0（`Aff2=0, Aff1=0..5`）和 Cluster 1（`Aff2=1, Aff1=0..1`）逐核发 SGI 并跳过本核，保护 `x1/x8/x10/x19..x22/x30`。

---

## 3. 当前产物与实机测试方法

### 已有镜像
- **最新 UEFI 临时启动镜像（4.6 MB）**：`/home/Water500t/windows/pista-realme-gt7pro-uefi/dist/Mu-pista.img`（`2026-12-01 22:34` 编译）
- **WinPE `userdata` 稀疏镜像（707 MiB，已由网友刷入）**：`/home/Water500t/windows/win11-arm64/winpe_userdata_sparse.img`
- **原始 Windows 11 ARM64 ISO**：`/home/Water500t/windows/win11-arm64/Windows11_Client_arm64_zh-cn_26300_9457.iso`

### 实机测试命令（无需重刷 `userdata`）
```bash
fastboot boot Mu-pista.img
```
开机菜单选 `Windows (ACPI)`，观察小窗户下方白点是否开始持续转圈并进入 WinPE 界面。

### 安全红线（必须持续遵守）
- **严禁**切换 A/B 槽位，**严禁**刷写 `recovery_a` / `xbl` / `abl` / `modem` / `efs`。
- 保持 `Android` 与 `ESP Linux` 入口不受影响（ACPI 仅在 `Windows (ACPI)` 路径安装）。
- 如需重刷 `userdata`，务必使用 Android Sparse 镜像并加 `-S 256M`（裸 800 MiB 镜像会超过 OPLUS ABL `max-download-size` 卡住）。

---

## 4. 下一轮接手后的排查路线图

### 分支 A：最新镜像成功转圈进入 WinPE
1. 在 `overlay/Platforms/Realme/pistaPkg/Acpi/DSDT.asl` 中按 `pista.dts` 真实基址/中断补入 UFS（`0x01D84000`）与 USB（`dwc3`）ACPI 设备节点并重新运行 `tools/build_acpi.py`。
2. 准备高通 SM8750 / ARM64 Windows 驱动（`qcufs`、USB、触摸/显示）并注入 `boot.wim` / `install.wim`。
3. 稳定后将 `PistaAcpi.c` 中 `ExitBootServices` 的 2 秒 `Stall` 移除或缩减。

### 分支 B：最新镜像仍在白点处重启
按优先级依次收敛（全部只需 4.6 MB `Mu-pista.img`，先不折腾 707 MiB `userdata`）：
1. **单核 `MADT` 定性实验（1 分钟出包）**：临时将 `MADT` 中 CPU1..7 的 `Flags` 置 `0`（仅启用 CPU0），一秒区分问题是：
   - **单核能进 WinPE** → 100% 锁定在多核 `PSCI CPU_ON` 或副核 GICR/IPI 初始化；
   - **单核仍在白点重启** → 100% 是单核阶段 `ntoskrnl` / `acpi.sys` 早期 BSOD 或系统寄存器陷入。
2. **检查 `PSCI_MEM_PROTECT` 勘误**：如需要，在 `PistaShellCode.h` 中追加 `HAS_PSCI_MEMPROTECT_FAILING_ERRATA` 补丁。
3. **抓出 Windows 蓝屏 Stop Code**（若单核也重启）：修改 `extracted/efi/microsoft/boot/bcd` 开启 `sos=on`、`bootux=disabled`、`recoveryenabled=no`、`hypervisorlaunchtype=off`，并在 `boot.wim` 的 `SYSTEM` 注册表关闭 `CrashControl\AutoReboot = 0`，让蓝屏停留在屏幕上直接拍屏定位。

---

## 5. 全量构建与校验命令

```bash
cd /home/Water500t/windows/pista-realme-gt7pro-uefi

# 1. 重新生成并校验 ACPI 表
python3 tools/build_acpi.py
python3 tools/build_acpi.py --check

# 2. 单元测试与静态校验（当前 63/63 PASS, 0 errors, 0 warnings）
python3 -m unittest discover -s tests -q
python3 tools/verify_overlay.py
python3 tools/patch_drivers.py --check

# 3. 编译并校验 dist/Mu-pista.img
./scripts/build.sh
python3 tools/check_image.py --img dist/Mu-pista.img
```
