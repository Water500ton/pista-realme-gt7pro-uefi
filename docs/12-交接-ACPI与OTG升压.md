# 12 · 历史交接：ACPI 与早期 OTG 排查

> **后续更新（2026-11-30）**：本页保留上一轮排查记录；供电路径和下一步以 [13 · OTG 实现与验证](13-OTG实现与验证.md) 为准。原厂源码确认 `otg_boost_src=0` 是 PMIC/ADSP 分支，OVP→booster GPIO 只在 EXTERNAL=1 分支执行。下面 §3–§5 中由空桩推出“必需未知 OTG_EN/FET”的部分为**已撤回推断**，不可据此写寄存器。GPIO +0x18 也不是 SetConfig，GetConfig 不含输出电平。纠正证据见 [原厂契约](re/04-原厂OTG路径与GLINK契约.md) 与 [UEFI ABI](re/05-UEFI-SPMI与GLINK协议.md)。新驱动已实现并编译，供电仍待真机验证。

> 交接日期：2026-11-30
> 适用仓库：[pista-realme-gt7pro-uefi](https://github.com/Water500ton/pista-realme-gt7pro-uefi)（工作区 `/home/Water500t/windows/pista-realme-gt7pro-uefi`）
> 下游目标：让 realme GT7 Pro（pista / SM8750）能启动 Windows PE / WoA
> 配套逆向原始报告：本目录 [`docs/re/`](re/) 下三份（**改动前必读**）

---

## 0. 一页总结

| 事项 | 状态 | 证据 |
| --- | --- | --- |
| Windows 所需的 ACPI 表（RSDP/XSDT/FADT/MADT/GTDT/DSDT） | **完成并真机验证** | 真机打印 `SELF-TEST PASSED` |
| `Windows (ACPI)` 启动入口 + 门控（不影响 Android/Linux 走 DT） | **完成并真机验证** | 菜单出现、找不到 Windows 时不装表 |
| 完整固件编译 | **通过** | `./scripts/build.sh RELEASE` → `PROGRESS - Success` |
| Type-C 主机模式 5V（OTG boost） | **未完成**，根因已定位 | 见 §3：固件里 VBUS 使能是**空桩** |
| 启动 Windows PE | **被 §3 阻塞** | 无 5V → U 盘不枚举 |

**下一步就是一件事**：实现充电器侧 OTG 使能序列，让 VBUS 真的输出 5V。见 §4。

---

## 1. 这轮新增/修改了什么

未提交改动（13 项，`git status`）：

```
 M dist/Mu-pista.img                     # 重新编译的固件（含 PistaAcpi）
 M docs/07-可用配置与引导.md              # 菜单加了 Windows (ACPI)
 M overlay/.../Include/ACPI.inc          # 记录"为什么不用 AcpiTableDxe"
 M overlay/.../Include/DXE.inc           # 加入 PistaAcpi.inf
 M overlay/.../Library/PlatformBootOptionsLib/PlatformBootOptions.c  # 第4个菜单项
 M overlay/.../pista.dsc                 # 声明 PistaAcpi
 M tools/verify_overlay.py               # ACPI 接线静态校验（含负向测试）
?? docs/11-ACPI与Windows.md              # ACPI 主文档
?? docs/re/                              # 三份逆向报告（本文件依赖它们）
?? overlay/.../Acpi/                     # DSDT.asl + DSDT.aml
?? overlay/.../Application/PistaAcpi/    # UEFI 应用（PistaAcpi.c/.inf/AcpiTables.h）
?? tests/                                # test_acpi.py（8 项，全过）
?? tools/build_acpi.py                   # 表生成器
```

**核心文件**：

| 文件 | 作用 |
| --- | --- |
| [`tools/build_acpi.py`](../tools/build_acpi.py) | 从 `pista.dts` 取 GIC/定时器/MPIDR，生成 FACP/APIC/GTDT，`--check` 防过期 |
| [`Acpi/DSDT.asl`](../overlay/Platforms/Realme/pistaPkg/Acpi/DSDT.asl) | 最小 DSDT：8 个 `ACPI0007`，`_UID` 0..7 |
| [`Application/PistaAcpi/PistaAcpi.c`](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.c) | 运行时建 RSDP/RSDT/XSDT、回填 FADT→DSDT、装表、启动 bootmgfw、失败撤表；**还含本轮加的诊断代码（VBUS/PMIC GPIO），交接后建议清理** |
| [`tests/test_acpi.py`](../tests/test_acpi.py) | 离线校验（表结构 + 与 DTB 交叉 + 4KiB 布局 + 反臆造护栏） |

---

## 2. ACPI 部分（已完成，可当基线）

### 2.1 表内容

| 表 | 长度 | 关键字段 |
| --- | --- | --- |
| FACP | 276 B (rev 6) | `HARDWARE_REDUCED_ACPI` + `LOW_POWER_S0_IDLE` (flags `0x00300000`)、PM profile 8(Tablet)、`ARM_BOOT_ARCH=0x0001`(PSCI/SMC)、**Reset 寄存器故意留空** |
| APIC | 709 B (rev 5) | 8×GICC(80B) + 1×GICD(25B)；GICD `0x16000000`、GICR `0x16080000 + i*0x40000`、GIC v3 |
| GTDT | 96 B (rev 2) | GSIV 29/30/27/26，flags `0x4`，无 platform timer |
| DSDT | 353 B | 8×`ACPI0007`，`_UID` 0..7 |

### 2.2 真机确认的事实（不要再凭 DTS 猜）

- **GICR 帧 = 线性**：`0x16080000..0x16240000`，UID0..5→`0x16080000..0x16140000`，UID6/7(MPIDR `0x10000/0x10100`)→`0x16200000/0x16240000`，8/8 匹配（读 `GICR_TYPER` 的 `Affinity_Value` 得到）。
- **定时器 PPI 是边沿触发**：`GICR_ICFGR1`(SGI_base `0xC04`) 读回 `0x00000000`，与厂商 GTDT `flags=0x4` 一致；**DT 里的 `IRQ_TYPE_LEVEL_LOW` 与硬件不符，忽略**。
- 插充电器时 `GetVbusDetect` 能正确变 1 —— 可当"VBUS 是否到位"的判据（无电压表时用）。

### 2.3 启动时序（`PistaAcpi` 当前实现）

```
选中 Windows (ACPI)
 → 升压/VBUS 尝试（§3，未成功）
 → 扫卷打印 "N volume(s): mmc USB"
 → 找 \EFI\Microsoft\Boot\bootmgfw.efi
 → 找到：装 ACPI → StartImage（升压保持）
   找不到：诊断屏（PMIC GPIO 探针、ACPI 自检）→ 撤表 → 返回菜单
```

ACPI 只在**这个入口**安装；Android / ESP Linux 仍走设备树，不受影响。

---

## 3. USB 主机 5V：根因（已查到底）

### 3.1 一句话

**固件里"闭合 VBUS FET"的充电器回调是空桩**（`mov x0, xzr; ret`），所以任何 `SetVbusEn` 都只会返回成功而不做事。OTG 升压引脚我们能配，但 5V 送不到座子上。

### 3.2 证据链

```
UsbPwrCtrl.SetVbusEn(port=0, enable=1)
  → UsbPwrCtrlDxe 0x4B68：cfg=[0x8428]+port*0xC8，端口类型 = cfg+0x50
  → pista 两个端口都是 type 2
  → 0x4C30 → bl 0x546C → 回调 = [0x8438]+0x60
  → [0x8438] = 充电器协议 GUID ae6ae96e-483f-42ae-9cc1-9fac1b584728（PmicDxe .data 0x80B8）
  → iface .data 0x412C8，+0x60 = 0x29D14 = "mov x0,xzr; ret"   ← 空桩
  → 同接口 +0x80 = 0x29778 是真实实现（VBUS 状态读），所以读能工作
```

补充：该接口 46 个槽里 **29 个是空桩**；`EFI_USB_CONFIG_PROTOCOL` 在 pista 上因 **平台类型 0x1D** 整体短路（0x6034 起 `cmp #0x1d` 直接空返回 success）；`Oplus` 充电器协议（28 槽）**没有 OTG/VBUS 槽**。

### 3.3 已做过的实验（避免重复）

| 尝试 | 结果 |
| --- | --- |
| 用 PMIC GPIO 协议配置 `(SID8, gpio7)` 6 步 | 全 Success，`GetConfig` 回读**确有变化**（写入是真的） |
| `EFI_USB_CONFIG.StartController(host)` + `EnableVbus` | 返回 Success 但无效（0x1D 短路） |
| 直连 `UsbPwrCtrl.SetVbusEn(0,1)` | Success，但 `GetVbusDetect` 仍 0、U 盘不枚举 |
| 插充电器验证读路径 | `detect=1` ✓（读接口可靠） |

---

## 4. 下一步：自己实现充电器 OTG 使能（本次交接的核心任务）

### 4.1 需要什么

一条**充电器侧的 OTG 使能序列**（PMIC 充电器寄存器），顺序大致：

```
1) OVP 使能        PMIH010X(SID7) gpio11 → 0 基 (7,10)   [已有实现]
2) 升压使能        PM8550VE(SID8) gpio8 → 0 基 (8,7)     [已有实现]
3) 充电器 OTG_EN   充电器外设寄存器（未知，需从内核驱动取）
4) VBUS FET 打开   UsbPwrCtrl.SetVbusEn 依赖它
```

第 3 步是缺口。来源优先级：

1. **realme/OPPO 公开内核源码**里 `oplus_chg` / `oplus_charger` / `smb` 相关驱动，找 OTG/boost 使能函数（关键字：`otg_switch`、`otg_en`、`boost_en`、`OTG_EN`、`CHG_OTG`）；
2. 参考 Linux 上游 `qcom` charger 驱动 + `pmic_glink` 的 OTG 命令序列；
3. 最后手段：真机用 Linux 侧的寄存器跟踪（`devmem`/`i2cdetect` 不可用于 SPMI，但可以从内核日志/调试节点拿）。

### 4.2 落地方式（二选一）

**方案 A：补空桩（推荐，改动最小）**
- 目标：让 `[0x8438]+0x60`（PmicDxe `0x29D14`）不再空返回，而是执行 OTG 序列。
- 手段：`tools/patch_drivers.py` 里加一条对 `PmicDxe.efi` 的二进制补丁 —— 但**空桩空间不足以写完整序列**，实际做法是把 `0x29D14` 改成跳转到自己在 `PistaAcpi` 里注册的回调（不可行），或改成"调用另一个已有函数"。
- 现实结论：**方案 A 只适合"空桩改成 ret 某个真实现"**；写完整序列更可能走方案 B。

**方案 B：在 `PistaAcpi` 里自己做（推荐，可控）**
- 用已逆向的 **PMIC GPIO 协议**做 1)2)（已实现）。
- 第 3) 步需要 **SPMI 写**：
  - 需要先逆向 `SPMI.efi` 的 `EFI_SPMI_PROTOCOL`（GUID / vtable / `SPMI_WRITE` 签名），这一项**尚未做**；
  - 或者复用 `PmicDxe` 里已有的 charger 外设读写函数（若有非桩实现，可定位后调用）。
- 顺序保持 OVP → booster → OTG_EN → VBUS，退出时反向；`ExitBootServices` 前务必关闭。

### 4.3 验收标准（不需要电压表）

1. `UsbPwrCtrl.GetVbusDetect(0)` 从 0 变 **1**（插 U 盘时）；
2. `PistaAcpi` 的 `boot: N volume(s): ... (USB=1)` 出现；
3. 能 `ls` 到 U 盘上的文件。

### 4.4 风险

- **充电器寄存器写错会影响充电/电池**，甚至损伤电池；必须先在小范围试、随时可断电。
- 只允许 `fastboot boot` 验证，**不要 flash**；不要切 A/B 槽位。
- 插着充电器时输出 VBUS 会回灌，实验时拔掉充电器。

---

## 5. 关键逆向数据速查

> 完整证据（偏移、反汇编、复现命令）见 [`docs/re/`](re/)。这里只放接手即用的常量。

### 5.1 PMIC GPIO 协议（写 GPIO，已验证可用）

```
GUID : {4BC5C6D7-4CA4-8835-D1BC-D29CC2025D4A}      (PmicDxe.efi .data 0x3B0B8)
iface: +0x00 u64 Revision=0x30000，+0x08 起 14 个函数指针，全部不传 This
签名 : (UINT32 PmicIndex, UINT32 Gpio, UINT32 Value)   // PmicIndex == SPMI SID
槽位 : +0x08 Enable(0x46 bit7)   +0x10 SetCfgMode(0x40 mask3,1=out)
       +0x40 SetVoltageSource(0x41)  +0x48 SetOutType(0x45 bit4-5)
       +0x50 SetOutputLevel(0x44 bit7) +0x58 SetOutDrvStr(0x45)
       +0x60 SetFunction(0x44 low4)   +0x68 GetConfig(只读)
       +0x70 PullSel(0x42, 5=bias disable)
GPIO  : 寄存器基址 = 0x8800 + 0x100*gpio（0 基）；DT gpioN → 参数 N-1
实测  : idx0-13 探测结果 "x+xoxoo+oxxxx" ⇒ SID8 是 8 个 GPIO、0 基成立
厂商范例: PmicDxe 0x7E5C OplusSetPmicGpioStatus（本仓库已照抄其 6 步序列）
```

### 5.2 USB 相关协议

```
EFI_USB_CONFIG_PROTOCOL {E722B03F-B250-42CE-8EBD-5BD51812D037}  rev 0x20001
  +0x50 StartController(This, CoreNum, Mode)   Mode: 1=HOST/DFP, 4=DEVICE/UFP
  +0x98 GetUsbVbusState(This, CoreNum, UINT32*)
  +0xA0 EnableVbus(This, CoreNum)
  +0x8C Mode 字段（在 0x1D 平台上不可信）
  ⚠ 平台类型 0x1D 时 0x6034 / 0x6C3C 全部空返回 success

UsbPwrCtrl {E07DF17E-E79E-4150-9378-50623A14994A}
  +0x10 GetVbusDetect(port, BOOLEAN*)      ← 可靠，可当判据
  +0x18 GetVbusSourceOK(port, BOOLEAN*)
  +0x50 SetVbusEn(port, enable)            ← 注意：不传 This（反汇编 0x6098–0x60B0 实证）

充电器协议 {ae6ae96e-483f-42ae-9cc1-9fac1b584728}（PmicDxe 提供，iface 0x412C8）
  +0x60 SetVbusEn 回调 = 0x29D14 = mov x0,xzr; ret      ← 缺口所在
  +0x80 = 0x29778 = 真实实现（VBUS 状态读）

Oplus 充电器协议 {618046FF-4742-46CF-A782-096387A7872A}
  QcomChargerDxeLA .data 0x23108，iface 0x233D8，28 槽，无 OTG/VBUS 槽
```

### 5.3 硬件事实（来自原厂 DT）

```
升压使能：PM8550VE(SID8) gpio8    active=output-high/drv3/pull-disable/VIN0
OVP     ：PMIH010X(SID7)  gpio11  active=output-high
DT 节点 ：/soc/qcom,pmic_glink/qcom,battery_charger
          qcom,otg-booster-en-gpio = <&pm8550ve_gpios 8 0>
          qcom,otg-ovp-en-gpio     = <&pmih010x_gpios 11 0>
          qcom,otg_boost_src = <0>
```

---

## 6. 构建 / 测试环境

### 6.1 构建

```bash
cd /home/Water500t/windows/pista-realme-gt7pro-uefi
./scripts/build.sh RELEASE          # 约 1–2 分钟，产物 dist/Mu-pista.img
```

首次构建的环境坑（已在本机解决，换机器要重做）：

- Mu-Silicium 需要子模块；本机用 `--depth 1` 拉取 `Mu_Basecore` / `Common/Mu` / `Common/Mu_OEM_Sample` / `Silicium-ACPI`。
- `libfdt` 是 Mu_Basecore 的嵌套子模块，路径为 `MdePkg/Library/BaseFdtLib/libfdt`（源码在其中的 `libfdt/` 子目录）。
- `Project-Silicium/Device-Binaries` 与 `openssl` 子模块在本机未完整拉取，是用 `overlay/Binaries/pista` 内容 + 空仓库占位绕过 stuart 校验的（`git update-index --cacheinfo`），**换机器建议正常 `--recursive` clone**。
- 无 mono 时 `scripts/build.sh` 会自动禁用 nasm NuGet 依赖。
- 离线 ACPI 工具：`iasl` 源码编译在 `/home/Water500t/windows/toolchain/acpica-R2025_04_04/generate/unix/bin/iasl`；`build_acpi.py` 会自动找它。

### 6.2 测试

```bash
# 手机进 fastboot（关机后 音量上+音量下+电源）
/usr/bin/fastboot boot /home/Water500t/windows/pista-realme-gt7pro-uefi/dist/Mu-pista.img
# 拔掉刷写线 → 插 OTG 转接头 + U 盘 → 开机按音量上进菜单 → 选 "Windows (ACPI)"
```

> ⚠ 本机 `fastboot devices` 可能因 USB 权限为空，需要用户在自己的终端执行。

### 6.3 回归校验（改完必跑）

```bash
python3 tools/build_acpi.py --check
python3 -m unittest discover -s tests      # 8 项
python3 tools/verify_overlay.py            # 0 error
```

---

## 7. 未决 / 建议清理

1. **`PistaAcpi.c` 里的诊断代码**（PMIC GPIO 探针、VBUS 试验、多屏暂停、路标 `[A]..[E]`）是排查用的，定稿前建议用 `#if` 或移除，只保留 ACPI 主流程。
2. **ACPI 侧仍待 Windows 验证**：表结构已真机确认，但 Windows 是否接受这套最小表、能否进内核初始化，仍需 bootmgfw 实测。
3. **SPMI 协议尚未逆向**——方案 B 的第 3 步依赖它。
4. **`dist/Mu-pista.img` 已纳入 git**（仓库约定保留预编译基镜像），提交前确认这是想发布的版本。
5. 工作区临时目录（`Mu-Silicium/`、`linux-upstream/`、`edk-mde/`、`toolchain/`、`docs/re` 之外的三份原始报告副本）都可清理，`Mu-Silicium/` 在 `.gitignore` 内。

---

## 8. 禁区（重申）

- 严禁切 A/B 槽位、严禁覆盖 `recovery_a`、`xbl`/`abl`/`modem`/`efs`。
- 只在当前活动槽位操作；先 `fastboot boot` 验证，确认稳定后再考虑 `fastboot flash boot_a`。
- 回滚：`fastboot flash boot_a <原厂 boot.img>`。
- 写充电器/PMIC 寄存器前，先确认可断电、可重启恢复。
