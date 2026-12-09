# 11 · ACPI 与 Windows on ARM 启动路径

本页记录为 realme GT7 Pro（`pista` / RMX5010，SM8750）补的第一块 Windows 基础：**一套最小、可校验、只对 Windows 启动路径生效的 ACPI 表**。

它不足以让 Windows 日常可用，但它把“Windows 根本看不到任何 ACPI”变成“Windows 能拿到 CPU/GIC/定时器描述”，这是后续所有驱动工作的前提。

---

## 1. 为什么不是“打开 AcpiTableDxe”

原工程 `pista.dsc` 与 `pista.fdf` 里 `AcpiTableDxe` / `AcpiPlatformDxe` / `AcpiTables.inf` 一直是注释状态，原因不是忘了：

- 现有 Android 与 ESP Linux 都靠 `gFdtTableGuid` 里的设备树启动。
- 一旦固件无条件发布 RSDP，**Linux arm64 会优先走 ACPI**，现有 Linux 启动会直接退化或失败。

所以本方案把 ACPI 做成**按入口门控**的：

| 启动项 | 硬件描述 |
| --- | --- |
| `Android`（默认） | 设备树，不变 |
| `ESP Linux` | 设备树，不变 |
| `UEFI Shell` / `Mass Storage` | 不变 |
| **`Windows (ACPI)`（新增）** | 运行时安装 ACPI 表 → 启动 `\EFI\Microsoft\Boot\bootmgfw.efi` |

`BootShim`、`AndroidBoot`、`EspLinuxBoot`、`APRIORI.inc`、`DXE` 里的高通驱动、`MemoryMapLib` 都没有改动。

---

## 2. 新增内容

| 文件 | 作用 |
| --- | --- |
| [`Acpi/DSDT.asl`](../overlay/Platforms/Realme/pistaPkg/Acpi/DSDT.asl) | 最小 DSDT：8 个 `ACPI0007` 处理器，`_UID` 0..7 |
| [`Acpi/DSDT.aml`](../overlay/Platforms/Realme/pistaPkg/Acpi/DSDT.aml) | 上面用 `iasl` 编译出的产物（随仓库提交，作为生成器输入） |
| [`tools/build_acpi.py`](../tools/build_acpi.py) | 从板级 DTS 取事实，生成 FADT/MADT/GTDT 与 C 头文件；`--check` 校验产物是否过期 |
| [`Application/PistaAcpi/`](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi) | UEFI 应用：建表 → 装 RSDP → 启 Windows，失败时撤表 |
| [`Application/PistaAcpi/AcpiTables.h`](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/AcpiTables.h) | 自动生成的表字节数组（**不要手改**） |
| [`tests/test_acpi.py`](../tests/test_acpi.py) | 离线校验：表头/长度/校验和/UID/MPIDR/GSIV/对齐/护栏 |
| [`Include/ACPI.inc`](../overlay/Platforms/Realme/pistaPkg/Include/ACPI.inc) | 记录为什么经典 AcpiTableDxe 路径仍然关闭 |

生成的文件：

- `FACP` 276 字节（ACPI 6.x FADT）
- `APIC` 709 字节（8×GICC + 1×GICD）
- `GTDT` 96 字节（无 platform timer）
- `DSDT` 353 字节
- `RSDT` / `XSDT` / `RSDP` 由应用在运行时按上表链接生成

运行 `tools/build_acpi.py` 还会把四张表导出到 `dist/acpi/`，可直接用 `iasl -d` / `acpidump -d` 复核。

---

## 3. 数据来源（不臆造）

所有板级数值都来自仓库内的原厂设备树 [`overlay/Resources/DTBs/pista.dts`](../overlay/Resources/DTBs/pista.dts)，由 `build_acpi.py` 解析后校验：

| 事实 | 取值 | DTS 出处 |
| --- | --- | --- |
| GICv3 分发器 | `0x16000000`，64 KiB | `intc: interrupt-controller@16000000` |
| GICv3 重分发器 | `0x16080000`，2 MiB，步长 `0x40000` | 同上 `reg` + `redistributor-stride` |
| CPU MPIDR | `0,0x100,0x200,0x300,0x400,0x500,0x10000,0x10100` | `cpus/cpu@*` 的 `reg` |
| 架构定时器 PPI | 13 / 14 / 11 / 10 → GSIV 29 / 30 / 27 / 26 | `arch_timer: timer` 的 `interrupts` |
| PSCI conduit | SMC（非 HVC） | `psci { method = "smc" }` |

生成器**不接受**“同 SoC 所以应该一样”的假设：它直接读这台机器的 DTB，读不到就报错退出。这也是为什么没有采用 Silicium-ACPI 里现成的 Kailua 表——Kailua 实际是 SM8550 参考平台，GIC 在 `0x17100000`、重分发器在 `0x17180000`、定时器块在 `0x17420000`，MPIDR 是 `0..0x700`，与 pista 全部不一致。仓库里其他 Realme/OnePlus 机型目录同理不可直接套用。

已核对过、**有意照抄**的只有两处 Qualcomm 参考固件的布局约定（不是数值）：GICC 子表 80 字节、GICD 子表 25 字节（尾部 4 字节保留），以及定时器 flags 用 `0x4`（Always On，不覆盖触发/极性）。

---

## 4. 每张表里到底写了什么

**FADT（rev 6, 276 B）**
- `HARDWARE_REDUCED_ACPI` + `LOW_POWER_S0_IDLE_CAPABLE`（`0x00300000`），与厂商参考固件一致。
- `ARM_BOOT_ARCH = 0x0001`：PSCI compliant，SMC。
- PM profile = 8（Tablet）。
- **Reset 寄存器留空**（`RESET_REG_SUP = 0`）。没有把 Kailua 的 `0x9020B4`（PMIC EmbeddedControl 复位）照抄过来——那是另一块板的地址。Windows 会退回 `EFI RuntimeServices->ResetSystem()`，本固件有 `ResetSystemRuntimeDxe`。

**MADT（rev 5, 709 B）**
- 8 条 GICC（type `0x0B`）：`CPU Interface Number` = `Processor UID` = 0..7，`Enabled`，性能中断 GSIV 23（PPI 7），重分发器基址 `0x16080000 + i*0x40000`，MPIDR 取自 DTS。
- 1 条 GICD（type `0x0C`）：`0x16000000`，GIC version 3。
- 效率等级：UID 0..5 = 0，UID 6..7 = 1（对应两簇）。

**GTDT（rev 2, 96 B）**
- 只描述系统寄存器定时器：29/30/27/26，flags `0x4`。
- `Platform Timer Count = 0`：DTS 里的 MMIO 定时器帧（`0x16800000`）没有被写进来，避免在没有 Windows 侧验证的情况下多描述一个设备。

**DSDT**
- 只有 8 个 `ACPI0007`，`_UID` 与 MADT 的 `Processor UID` 一一对应。没有 UFS、USB、GPIO、PMIC、触摸、音频、PCIe 节点。

**RSDP / RSDT / XSDT（运行时）**
- 在 `EfiACPIReclaimMemory` 里分配一页，4 KiB 内 16 字节对齐排布。
- 同时安装到 `gEfiAcpi20TableGuid` 与 `gEfiAcpi10TableGuid`（后者指向同一 RSDP，前 20 字节即 ACPI 1.0 结构）。
- 分配用 `AllocateMaxAddress`（上限 4 GiB），因为 RSDT 条目是 32 位。

---

## 5. 怎么用

### 5.1 重新生成表（改了 DTB 或 DSDT 之后）

```bash
python3 tools/build_acpi.py            # 需要 iasl（pacman -S acpica-tools / apt install acpica-tools）
python3 tools/build_acpi.py --check    # CI/离线只需 iasl 或已提交的 AML
python3 -m unittest discover -s tests  # 离线校验
python3 tools/verify_overlay.py        # overlay 静态校验（已包含 ACPI 接线检查）
```

### 5.2 编译固件

```bash
./scripts/build.sh RELEASE
```

### 5.3 准备 Windows 侧

把 Windows ARM64 的启动文件放到任意 FAT 分区（例如现有 `recovery_b` 那个 100 MiB ESP）的：

```
\EFI\Microsoft\Boot\bootmgfw.efi
```

应用会枚举所有 SimpleFileSystem，找到就用 `LoadImage` 启动；找不到就打印提示并**不安装 ACPI**（避免影响同一次开机里后续的 Linux 入口）。

### 5.4 启动

```bash
fastboot boot dist/Mu-pista-android.img   # 先零风险验证
# 开机按音量上 → 菜单选 "Windows (ACPI)"
```

菜单只会在找到 `bootmgfw.efi` 之后才继续；否则回到菜单。

---

## 6. 已经验证到什么程度

**已离线验证（可重复）**

- `iasl` 编译 DSDT 通过，AML 签名/长度/校验和/_UID 序列正确（353 B，8 个 `ACPI0007`）。
- 生成的 FACP/APIC/GTDT 用 `iasl -d` 反汇编复核：FADT rev 6 / HW-reduced / PSCI SMC / Tablet；MADT 8×GICC + GICD，重分发器 `0x16080000…0x167C0000`，MPIDR 命中 `0x10000/0x10100`；GTDT 29/30/27/26。
- `tests/test_acpi.py` 8 项全过（含与 DTB 的交叉校验、4 KiB 布局上限、以及“不许凭空加外设”的护栏测试）。
- `PistaAcpi.c` 用真实 MdePkg 头文件做了 `clang -fsyntax-only -fshort-wchar -Wall -Wextra` 检查，无告警。
- `tools/verify_overlay.py` 0 error，并已做负向测试（故意改错 GUID 能被抓出来）。
- **完整固件编译通过**：`./scripts/build.sh RELEASE` 成功，`PistaAcpi.inf` 以 `-Werror` 编译链接为 13 KiB 的 `PistaAcpi.efi`，镜像结构校验通过（`dist/Mu-pista.img` 4.6 MB，FVMAIN 9.12 MB / 104 个 FFS 文件）。
- **镜像内容已核实**：解压 FVMAIN 后确认其中含 `PistaAcpi` 的 GUID、8 处 `ACPI0007`、`FACP`/`APIC`/`GTDT` 表签名，以及菜单字符串 `Windows (ACPI)`。

**实机验证（2026-11-30，真机 fastboot boot）**

选中 `Windows (ACPI)` 后，设备打印 `SELF-TEST PASSED`，逐项确认：

- RSDP rev 2，ACPI 1.0 校验和与扩展校验和均为 0；
- XSDT 4 个条目全部非空且可解析（RSDT 同样 4 条）；
- FACP/APIC/GTDT/DSDT 四张表的签名、声明长度、校验和全部通过运行时复算；
- FADT 的 `Dsdt`（32 位）与 `X_DSDT`（64 位）都指向实际的 DSDT 地址——运行时回填正确；
- MADT 中 GICC 数量为 8；
- 退出前两张配置表 GUID 已撤回，Android/Linux 继续使用设备树。

这一轮证明的是**表本身**在真机上建得出来、装得进去、自洽且可撤回。它还没有证明 Windows 会接受这套表。

**仍待验证（只剩 Windows 侧行为）**

1. ~~**重分发器帧与 MPIDR 的对应关系**~~ —— **已实测确认**。`PistaAcpi` 直接读每个 `GICR_TYPER` 的 `Affinity_Value` 与 DTB 的 MPIDR 比对：真机帧布局就是线性的 `0x16080000 + i*0x40000`，UID 0..5 对应 `0x16080000..0x16140000`，UID 6/7（MPIDR `0x10000`/`0x10100`）对应 `0x16200000`/`0x16240000`，8/8 匹配，未触发修正。程序仍保留运行时校正逻辑，若换成帧序不同的硅片会自动改 MADT 并打印提示。
2. ~~**定时器 flags**~~ —— **已用硬件佐证**。`PistaAcpi` 读 CPU0 的 `GICR_ICFGR1`（SGI_base + `0xC04`）得到 `0x00000000`，即 PPI 13/14/11/10 均为**边沿触发**；这与厂商参考固件 GTDT 的 `flags = 0x4`（bit0=0 边沿、bit1=0 高有效、bit2=1 Always-On）一致。DT 里的 `IRQ_TYPE_LEVEL_LOW` 与硬件寄存器不符，故以硬件为准，保持 `0x4`。
3. **Windows 是否接受这套最小表**并能推进到内核初始化。这需要实机 `bootmgfw` 日志/串口或 KD。
4. **内存描述**。ACPI 侧没有 `_CRS` 内存设备，Windows 依赖 UEFI memory map；未做改动。

---

## 7. 距离“能装 Windows”还差什么

按依赖顺序，后面每一块都需要**真实的 Windows 驱动契约**才能写，而不是照抄 AML：

1. **存储**：UFS 控制器（`ufshc@1d84000`）的 Windows 驱动 + `_CRS`（寄存器、时钟、中断、IOMMU）。没有它连安装程序都进不去。
2. **显示/输入**：SimpleFb 已能显示，但 Windows 需要显示驱动或至少可用的 GOP 帧缓冲描述；触摸需要 `syna_tcm2` 的 Windows 侧驱动 + I2C/SPI + GPIO 中断。
3. **IORT**：SMMU/Stream ID 拓扑，只有确认 Windows SMMU 驱动可用后再加；`MCFG` 同理（PCIe/WCN7860）。
4. **PPTT / CSRT**：拓扑与 HAL 扩展。PPTT 要按 Oryon 实际缓存层级写，不能套 Kailua；CSRT 只有拿到匹配的 Qualcomm HAL 扩展才有意义。
5. **SPCR / DBG2**：本机调试口是 GENI UART（`0x0A9C000`），不是 16550/SBSA UART，所以在确认 Windows 侧串口路径前**故意不发**。
6. **电源/热/电池**：PMIC、充电、温度传感器的 ACPI 设备与 Windows 驱动。

---

## 7.1 USB 主机供电（2026-11-30 更新）

原 `UsbPwrCtrl.SetVbusEn` 调用落到 PmicDxe `0x29D14` 的 `mov x0,xzr; ret`，只说明这个 API 无动作。原厂源码进一步确认：本机完整 DT 的 `qcom,otg_boost_src=0` 选择 **PMIC/ADSP**，直接操作 OVP/booster GPIO 的代码只用于 **EXTERNAL=1**。因此旧的“拉脚后还必须找一个未知 PMIC OTG_EN/FET”是被撤回的推断；公开 AP 源码没有给出 ADSP 内部的寄存器序列。

本轮已在 Windows 路径接入按需加载的常驻 OTG 驱动，复现原厂 GLINK USB 属性契约：订阅通知 → AP_ENABLE → CID/DRP → SWITCH → 等待 source 通知 → 500mA 初测限流 → VBUS_ENABLE → ACK/电压验证 → 主机枚举。失败、返回菜单与拔出会尝试关电并回读，随后恢复本驱动改动的配置；BeforeExitBootServices 只有一次 best-effort 后备关电。

**实现、host 故障注入测试及 RELEASE 编译已完成，尚未真机验证供电，也未证明 Windows PE 可启动。** 远端服务可用性、额外 GET 的支持、source 状态 ADC 行为及 EBS 后 USB 读取均仍需验证。操作方法和限制见 [13 · OTG 实现与验证](13-OTG实现与验证.md)；原厂固定版本与二进制证据见 [04 · 原厂契约](re/04-原厂OTG路径与GLINK契约.md)、[05 · UEFI ABI](re/05-UEFI-SPMI与GLINK协议.md)。

## 8. 风险与回滚

- 只在**当前活动槽位**操作，**不切 A/B**、不碰 `recovery_a`、`xbl`/`abl`/`modem`/`efs`。
- 先 `fastboot boot`，确认菜单里 `Android` 仍能默认启动后再考虑 `fastboot flash boot_a`。
- 回滚：`fastboot flash boot_a <原厂 boot.img>`（见 [`docs/04`](04-风险与回滚.md)）。
- ACPI 只在 `Windows (ACPI)` 入口安装；`bootmgfw` 启动失败返回时，应用会主动撤掉两个配置表 GUID，避免同一次开机里 Linux 误走 ACPI。
