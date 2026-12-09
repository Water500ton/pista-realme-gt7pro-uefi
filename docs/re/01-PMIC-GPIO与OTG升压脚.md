# realme GT7 Pro（pista）Mu-Silicium UEFI：Type-C Host 模式 5V（OTG VBUS boost）逆向分析报告

- 分析对象：`/home/Water500t/windows/pista-realme-gt7pro-uefi/`（下称 repo）
- 分析日期：2026-11-30
- 约束：只读分析；除本文件外未修改 repo 内任何文件（repo 中已有的 `M`/`??` 状态在分析前就存在）。
- 工具：`llvm-objdump 23.1.5`、`strings`、`python3`（自写 AArch64 ADRP/ADD 解码器）、`dtc/libfdt`。
- 证据强度记号：**[强]** = 反汇编/二进制/DT 直接证明；**[中]** = 由多处间接证据交叉推出，仍建议真机复核；**[弱]** = 依赖外部资料或命名推断；**[未证]** = 无法从现有文件确定。

> 说明：对这三个 PE，`.text`/`.data` 的文件偏移与 VMA **完全相等**（`llvm-objdump -h` 可验：`PmicDxe.efi` = `.text@0x1000..0x3b000` + `.data@0x3b000..0x46000`；`QcomChargerDxeLA.efi` = `.text@0x1000..0x23000` + `.data@0x23000..0x25000`；`UsbPwrCtrlDxe.efi` = `.text@0x1000..0x8000` + `.data@0x8000..0x9000`）。因此下文给出的偏移可直接用于 hex 编辑器/`objdump`。

---

## 0. 结论速览

| 问题 | 结论 | 强度 |
|---|---|---|
| A. 只改 DTB 能否让现有 UEFI 代码拉高 PM8550VE(SID8) gpio8？ | **不能。** 三个驱动里没有任何一个解析 `qcom,otg-booster-en-gpio` / `qcom,otg-ovp-en-gpio`，甚至没有任何 "otg/booster/ovp" 逻辑；`boost-id-pin/value` 是 ADC 电阻 ID 识别，与 VBUS 使能无关，且其解析节点来自 `/sw/oplus_chg`（UEFI 配置 DT），不是本 repo 的平台 DTB。 | 强 |
| B. 走代码路线是否可行？ | **理论可行，且给出了确切的协议契约**：GUID `{4BC5C6D7-4CA4-8835-D1BC-D29CC2025D4A}`、接口结构（revision `0x30000` + 14 个函数指针，函数**不传 This**）、`Enable/SetCfgMode/SetOutputLevel/SetOutDrvStr/PullSel/GetConfig` 的偏移与语义、以及一套与现有 OPLUS 代码完全一致的调用序列。 | 强（协议本身）|
| B 的落地阻塞点 | ① `PmicIndex` 是不是 SPMI SID（本报告倾向“是”，[中]）；② gpio 编号是 0 基还是 1 基（倾向 0 基，即 DT gpio8 → 7，[中]）；③ 该构建里 PMIC GPIO 外设表是否真的被初始化（[未证]，必须先真机用只读 `GetConfig` 探测）。 | 见各节 |
| C. 主要风险 | 把参数写错可能操作到**别的 PMIC 的 GPIO**（摄像头复位/显示电源/电池 MOS 等，其中电池 MOS 误动作可能导致掉电）；不先使能 OVP 就使能 booster 有损坏外设/手机风险；充电器插着时输出 5V 会回灌。**不要用 flash 验证，先 `fastboot boot`。** | — |

**一句话**：DT 路线死了；代码路线可行，抓手是 PmicDxe 暴露的 QCOM PMIC GPIO 协议（现有 `OplusSetPmicGpioStatus` 就是范例），落地时用只读 `GetConfig` 先探明 `PmicIndex` 与 gpio 编号，再按“OVP(SID7 gpio11) → booster(SID8 gpio8)”的顺序使能，且必须用 VBUS 检测/角色做门控。

---

## 1. 已知硬件事实复核（来自平台 DTB）

`repo/overlay/Platforms/Realme/pistaPkg/FdtBlob/sm8750-realme-pista.dtb` 与 `repo/overlay/Resources/DTBs/pista.dtb` **逐字节相同**（md5 `90fb2fd8…`，1,611,199 B），即 UEFI 实际加载的 DTB 就是它。

用 libfdt 手工遍历（脚本见附录 A）：

```
phandle 0x6b8 -> /soc/qcom,spmi@c42d000/qcom,pm8550ve@8/pinctrl@8800
phandle 0x6b9 -> /soc/qcom,spmi@c42d000/qcom,pmih010x@7/pinctrl@8800
battery_charger (/soc/qcom,pmic_glink/qcom,battery_charger):
  qcom,otg-booster-en-gpio = <0x6b8 0x08 0x00>
  qcom,otg-ovp-en-gpio     = <0x6b9 0x0b 0x00>
  pinctrl-names = "otg_booster_en_active","otg_booster_en_sleep",
                  "otg_ovp_en_active","otg_ovp_en_sleep","subboard_temp_gpio_default"
```

pinctrl 子节点（`pista.dts` 行 23493/23503/23928/23938 附近）内容：

| 状态 | 引脚 | function | output | drive-strength | power-source | bias |
|---|---|---|---|---|---|---|
| `otg_booster_en_active` | PM8550VE@8 `gpio8` | normal | output-high | 3 | 0 | disable |
| `otg_booster_en_sleep`  | PM8550VE@8 `gpio8` | normal | output-low  | 3 | 0 | disable |
| `otg_ovp_en_active`     | PMIH010X@7 `gpio11` | normal | output-high | 3 | 0 | disable |
| `otg_ovp_en_sleep`      | PMIH010X@7 `gpio11` | normal | output-low  | 3 | 0 | disable |

PM8550VE 的 pinctrl 节点 `compatible = "qcom,pm8550ve-gpio"`、`reg = <0x8800>`、`#gpio-cells = <2>`，即 8 个 GPIO，GPIO 基址 0x8800，步长 0x100（与 Linux `PMIC_GPIO_ADDRESS_RANGE=0x100` 一致）。**[强]**

> 注意：DT 里 `qcom,otg-booster-en-gpio` 的 `<phandle 8 0>` 是 **Linux pinctrl 语义**，不是 UEFI 协议参数；UEFI 侧要用的编号是 (PMIC 索引, GPIO 序号)，见 §3.5/§3.6。

---

## 2. A：DT 路线分析（结论：走不通）

### 2.1 穷举搜索：三个驱动里没有 OTG/booster/OVP 逻辑

对 111 个 overlay 驱动（`overlay/Binaries/pista/QcomPkg/Drivers/**/*.efi`）做全量 `strings` 扫描：

- 只有 `QcomChargerDxeLA.efi`（及 `.patched.efi`）含 `boost-id-pin` / `boost-id-value`；
- **全仓没有任何 EFI 含 `otg-booster`、`otg_ovp`、`otg-boost` 之类的属性名**；
- `PmicDxe.efi` 关于 OTG 的字符串为 0，只有 `ext-boost-vdd` / `boost-cfg-bob`（这是 PMIC BOB 电压域配置，不是 VBUS）、`pm_vbus_driver.c`（VBUS 检测外设，不是升压）；
- `UsbPwrCtrlDxe.efi` 只有 `VbusDetect` / `SetVbusEn` / `SetVconnEn`，没有任何 boost/OTG 字符串；
- 三个驱动里 `otg` 这个词只出现在 `dwc3`/文件路径等无关串里（全仓扫描结果为空）。

→ **这些驱动不存在“读某个 DT 属性 → 拉 gpio8”的代码路径。** **[强]**

### 2.2 QcomChargerDxeLA 的 DT 根本不是平台 DTB，而是 `/sw` 配置 DT

关键字符串与代码引用（AArch64 `adrp+add` 解码得到；函数由最近 `BL` 目标推断）：

| 字符串 | 文件偏移 | 引用代码 | 所在函数 |
|---|---|---|---|
| `/sw/oplus_chg` | 0x1AC91 | 0x599C、0x59F4 | `parse_chg_dt` @0x5830 |
| `/sw/pmic/qcom-chgr-cfg/plt-common` | 0x21267 | 0x14F64、0x14FB0、0x15360 | @0x14F0C |
| `Locate DTBExtnProtocol failed: %r` | 0x1D965 | 0xCE7C | @0xC890 |
| `boost-id-pin` | 0x1B483 | 0x6618 | `parse_chg_dt` @0x5830 |
| `not support boost id pin\n` | 0x1B490 | 0x6634 | 同上 |
| `battery-id-pin` | 0x1B4AA | 0x6654 | 同上 |
| `boost-id-value` | 0x1B6EB | 0x6F34 | 同上 |
| `boost_id_pin=%d\n` | 0x1AB71 | 0x7D68 | get_boost_id @0x7D1C |

`parse_chg_dt` 一进门就用路径 `/sw/oplus_chg` 取节点（0x599C/0x59F4）。而平台 DTB 的顶层节点只有 `memory/aliases/chosen/firmware/cpus/reserved-memory/soc/hypervisor/__symbols__`，**既没有 `/sw` 也没有 `/pm`**。DTB 的 strings 区里 `gpio.sp`、`subnode-cache`、`gpio-map`、`pmic-sid`、`/pm/`、`boost-id` 全部 **-1（不存在）**。**[强]**

结论：QcomChargerDxeLA 的配置来自高通 XBL 时代的“PMIC/charger config DT”（DTBExtnProtocol 提供），**不是** `sm8750-realme-pista.dtb`。往本 repo 的 DTB 里加 `boost-id-pin` 不会被它读到；即便被读到也不产生 VBUS 使能（见 2.3）。

### 2.3 `boost-id-pin` / `boost-id-value` 的真实语义（不是 VBUS 开关）

`parse_chg_dt` 中（0x6610–0x6644）：
```
get_u32(node, "boost-id-pin", &g_boost_id_pin)   // g=0x23000+0x8d4
if (fail) { print("not support boost id pin"); g_boost_id_pin = 1000 (0x3E8); }
```
随后 `get_boost_id()` @0x7D1C：
```
print("boost_id_pin=%d", g_boost_id_pin);
if (g_boost_id_pin == 1000) return EFI_DEVICE_ERROR;
v3 = adc_read(g_boost_id_pin, 3);       // 0x7C44(pin, idx)
v1 = adc_read(g_boost_id_pin, 1);
... 置缓存标志
```
`0x7C44(pin, idx)` 把参数拼成 `0x20000000 | (pin<<4) | ((idx&3)<<15)`，通过某 ADC 协议（全局接口 `[0x23000+0x880]` 的 `+0x08`/`+0x18`）读数，并 `Sleep(50000us)`。

`boost-id-value` 在 0x6F34 按 **u8 数组**逐项读取（get_u8，默认 3），与 `silicon-battery-min/max`、`battery-id-pin/value`、`batt-info-array` 相邻——这是典型“ADC 读 ID 电阻 → 查表识别器件/电池型号”的实现。**它读的是 ADC 通道号与阈值表，不写任何 GPIO。** **[强]**

> 因此 `docs/11-ACPI与Windows.md` §7.1 里“QcomChargerDxeLA 找 boost-id-pin/value，所以打印 not support boost id pin 后放弃”这句只说对了一半：它确实会找这两个属性，但它们是 **ADC ID**，不是 OTG 使能；本 port 由于 `/sw` 节点不存在，连这段 parse 都未必执行到。建议后续修订该文档。

### 2.4 UsbPwrCtrlDxe 现状：VBUS 使能只委托给 charger 协议，不是 boost

`UsbPwrCtrlLib_SetVbusEn` @0x4B68（签名 `(UINT8 Port, UINT8 Enable)`）：
- 先 `GetHWInfo`（0x4354），按每端口 hw 描述 `[0x8428 + port*0xC8 + 0x50]` 分派：
  - `2` → `[x8+0x58]` 作为 handle 调 `0x546C`，后者跳 `(*[0x8438])->+0x60`（charger 协议的 VbusEn）；
  - `3` → 直接返回成功（无硬件动作）；
  - `1` → 返回 `EFI_UNSUPPORTED`。
- 全函数无任何 PMIC GPIO / boost 操作。

`UsbConfigDxe` 的 `Usb30InitHost` → `Usb30EnableVbus` 最终走的就是这条链（`UsbConfigDxe.efi` 0x6CFC→0x6034，`UsbPwrCtrlDxe` 0x4B68）。也就是说**开主机模式时现有代码只会去“请求 charger 开 VBUS”，而这块板子的 5V 升压使能脚不在 charger 芯片上，而在 PM8550VE gpio8 上**，所以没有 5V。**[强]**

### 2.5 DT 路线结论

- 没有代码读 `qcom,otg-booster-en-gpio`/`qcom,otg-ovp-en-gpio`（全仓字符串零命中）→ 补 DT 属性**没有任何消费者**。**[强]**
- 唯一的 “boost” 属性是 ADC ID 识别，且其解析根节点 `/sw/oplus_chg` 不在本 DTB。**[强]**
- 想靠“补 `/sw/pmic` 配置节点让 PmicDxe 注册 GPIO8”也不是“一条属性”的事：PmicDxe 的 PMIC 外设配置格式是 XBL 配置镜像，本 repo 没有该 config DT（FV 里唯一的 FDT 就是那 1.6 MB 平台 DTB，见附录 B）。**[中]**

**→ A：DT-only 路线不可行。**

---

## 3. B：代码路线（PMIC GPIO 协议）——确切的契约

### 3.1 gQcomPmicGpioProtocolGuid 的 16 字节值（.data 内定位）

在 `PmicDxe.efi` 中：

```
文件偏移 0x3B0B8（.data）, 16 字节:
  d7 c6 c5 4b  a4 4c  35 88  d1 bc  d2 9c c2 02 5d 4a
canonical GUID:
  {4BC5C6D7-4CA4-8835-D1BC-D29CC2025D4A}
```

**定位证据 [强]**：

1. 消费者代码（PmicDxe 内部 `OplusSetPmicGpioStatus`，函数体 0x7E5C–0x803C）在 0x7E6C–0x7E98 是这样调用的：
   ```
   7E6C  adrp x8, 0x42000
   7E70  mov  w21, w2          ; 第 3 参（enable）
   7E74  mov  w20, w0          ; PmicIndex
   7E78  adrp x0, 0x3B000
   7E7C  adrp x2, 0x42000
   7E80  mov  w19, w1          ; Gpio
   7E84  ldr  x8, [x8, #0x160] ; gBS
   7E88  add  x0, x0, #0xB8    ; x0 = GUID @0x3B0B8
   7E8C  add  x2, x2, #0x18    ; x2 = &gPmicGpioProtocol @0x42018
   7E90  mov  x1, xzr           ; Registration = NULL
   7E94  ldr  x8, [x8, #0x140]  ; gBS->LocateProtocol (offset 0x140 in EFI_BOOT_SERVICES)
   7E98  blr  x8
   7E9C  cbz  x0, ...
   7EA0..7EA8  失败时打印 0x334AA:
        "EFI_I2cOpenMosSwitching: gQcomPmicGpioProtocolGuid protocol failed!"
   ```
   `(GUID*, NULL, VOID**)` 正是 `LocateProtocol` 的签名；同函数随后的调试串逐个点名了协议操作（CfgMode/PullSel/SetOutDrvStr/SetVoltageSource/SetOutputLevel/Enable），因此该 GUID 就是 `gQcomPmicGpioProtocolGuid`。
2. 同一 16 字节 GUID 在 6 个驱动的 `.data` 里出现：PmicDxe（**提供者**）、ButtonsDxe(0x80F8)、DisplayDxe(0x4C2E8)、UsbConfigDxe(0x131B8)、OplusProject(0xA0E8)、OplusFpga(0x470A8)（另有 3 个 `.patched.efi` 副本）。其余驱动都是 `LocateProtocol` 方，符合“一个 PMIC GPIO 协议被多驱动使用”的形态（它们的具体调用形态未逐一核实，不作为本报告结论依据）。
3. `PmicDxe.efi` 与 `.patched.efi` 在 0x3B0B8、0x3B410、0x3BB80、0x7E5C–0x803C 区域**逐字节相同**（patch 只改了 0x41B4/0x41BC 与另外三处，见附录 C），因此本节结论对两个文件都成立。

### 3.2 协议安装点与接口结构

`PmicDxe` 中协议安装函数 @0x1750（由 PMIC 初始化函数 0x1570 在 0x1660/0x16AC 调用两次，分别对应两种平台分支）：

```
1750: sub sp,sp,#0x170 ; 保存 x29/x28
1760..1798: 取 gBS，x8 = [gBS+0x148]   ; InstallMultipleProtocolInterfaces
179C: add x1,x1,#0xB8        ; x1 = GUID @0x3B0B8
17AC: add x2,x2,#0x410       ; x2 = 接口 @0x3B410
...
1948: blr x8                 ; (Handle*, &GUID, &Iface, ... 其余协议对, NULL)
```

接口（`0x3B410`，运行时由 PE loader 加 image base）内容：

```
0x3B410: 0x0000000000030000     ; Revision = 3.0 (u64)         <- 注意不是 u32
0x3B418: 0x1B24   0x3B420: 0x1B44   0x3B428: 0x1B64
0x3B430: 0x1B84   0x3B438: 0x1BA4   0x3B440: 0x1BC4
0x3B448: 0x1BE4   0x3B450: 0x1C04   0x3B458: 0x1C24
0x3B460: 0x1C44   0x3B468: 0x1C64   0x3B470: 0x1C84
0x3B478: 0x1CA4   0x3B480: 0x1CC4
（0x3B488 是下一个协议接口，其 Revision = 0x10005，故本接口 = 8 + 14*8 = 0x78 字节，共 14 个函数）
```

所有函数指针在文件里都是 **RVA**（ImageBase=0），`.reloc` 中对应 `IMAGE_REL_BASED_DIR64`，加载基址由 PE loader 统一加。**[强]**

### 3.3 vtable：偏移、函数、参数、语义

签名约定：**这些函数不传 `This`**。消费者直接 `ldr x8,[iface]; ldr x8,[x8,#off]; blr x8`，`w0=PmicIndex, w1=Gpio, w2=Value`（`GetConfig`/`SetConfig` 用 `x2=ptr`）。返回值 x0：`0==EFI_SUCCESS`，失败固定为 `0x8000000000000007`（EFI_DEVICE_ERROR），由每个 wrapper 的 `csel` 统一转换。**[强]**

`PmicIndex` 参数在实现里先查表：`0x12E1C` 是 `get_pmic(idx)`，`cmp w0,#0xD; b.hi → NULL` 后 `ldr x0,[0x426A8 + idx*8]`（14 项表）。**[强]**

| 接口偏移 | wrapper | 实现 | 推断名称/语义 | 参数约束与写寄存器 | 强度 |
|---|---|---|---|---|---|
| +0x08 | 0x1B24 | 0x12138 | **Enable**（`GPIO_ENABLE_CTL` bit7） | `val==1` 时置 bit7，否则清；寄存器 0x46，mask 0x80 | 强（消费者串直接点名 “Enable fail”） |
| +0x10 | 0x1B44 | 0x121B8 | **SetCfgMode / 方向位** | `0..3`，寄存器 **0x40**，mask 0x3（LV/MV 的 mode dir：0=in,1=out,2=inout,3=analog） | 强（串 “CfgMode set fail”；寄存器语义=Linux `LV_MV_MODE_DIR_MASK 0x3`） |
| +0x18 | 0x1B64 | 0x122B8 | SetConfig（多寄存器读改写，带 ptr 参数） | `(idx,gpio,cfg*)` | 中（结构化 RMW，命名推断） |
| +0x20 | 0x1B84 | 0x12718 | 未知（一位/二选一寄存器） | `0..1` | 弱 |
| +0x28 | 0x1BA4 | 0x1279C | 未知（置位） | 2 参 | 弱 |
| +0x30 | 0x1BC4 | 0x12808 | 未知（0..4，one-hot） | `0..4` | 弱 |
| +0x38 | 0x1BE4 | 0x1291C | 未知（4 参，带非空 ptr，0..3 跳表） | `(idx,gpio,0..3,ptr)` | 弱 |
| +0x40 | 0x1C04 | 0x123A8 | **SetVoltageSource（VIN）** | `0..2`；先读 subtype(0x5)，写 **0x41** mask 0x7；仅 subtype 0x11/0x12/0x13 支持，LV(0x10) 返回 DEVICE_ERROR | 强（串 “SetVoltageSource set fail”） |
| +0x48 | 0x1C24 | 0x1249C | **SetOutType（push-pull/open-drain/open-source）** | `0..2`，写 **0x45** mask 0x30（bit4-5），值=val<<4 | 强（与 Linux `OUT_TYPE_SHIFT=4/MASK=0x3` 完全对应） |
| +0x50 | 0x1C44 | 0x12234 | **SetOutputLevel（输出电平）** | `0..2`，写 **0x44** mask 0x80（电平<<7） | 强（串 “SetOutputLevel hight/low set fail”） |
| +0x58 | 0x1C64 | 0x12518 | **SetOutDrvStr（驱动强度）** | API `0..2`；经转换器 0x125AC（表 @0x36ABD，mode=1）映射 **API 0→hw1, 1→hw2, 2→hw3**；写 **0x45** mask 0x3 | 强（串 + 转换表） |
| +0x60 | 0x1C84 | 0x1269C | **SetFunction（normal/paired/func1..4/dtest1..4）** | `0..9`，写 **0x44** mask 0xF（LV/MV 的 function sel） | 强（范围 0..9 与 Linux `pmic_gpio_functions[]` 10 项一致） |
| +0x68 | 0x1CA4 | 0x12A0C | **GetConfig（只读）** | `(idx,gpio,cfg*)`；只读多个寄存器后填结构 | 强（全函数只有 read，无 write；是唯一安全探针） |
| +0x70 | 0x1CC4 | 0x12CB0 | **PullSel（上下拉）** | `0..5`，写 **0x42** mask 0x7。5 = `PMIC_GPIO_PULL_DISABLE` | 强（串 “PullSel set fail”；Linux 定义 DOWN=4, DISABLE=5） |

字段偏移表在文件 `0x3BB80`（`u16[0]=0x100` 是每 GPIO 步长；`u16[1]=0x05`(subtype)、`u16[14]=0x40`、`u16[15]=0x41`、`u16[16]=0x42`、`u16[18]=0x44`、`u16[19]=0x45`、`u16[20]=0x46`），由注册函数 0x12D2C 存进每个 PMIC 的 GPIO 描述符（`[entry+0x10]`）。**[强]**

> 0x44/0x45/0x46 这一组寄存器 + `0x40` 低 2 位方向位，是 **PMIC GPIO LV/MV 子类型** 的寄存器布局（对照 Linux `pinctrl-spmi-gpio.c`：`LV_MV_MODE_DIR_MASK=0x3`、`LV_MV_OUTPUT_INVERT=0x80@0x44`、`OUT_STRENGTH_SHIFT=0@0x45`、`MASTER_EN_SHIFT=7@0x46`）。这也解释了为什么该 UEFI 协议只对 LV/MV GPIO 有意义；PM8550VE 的 GPIO 是否 LV/MV 子类型需真机确认。**[中]**

### 3.4 现成范例：PmicDxe 内部 `OplusSetPmicGpioStatus`（0x7E5C）

这是 OPLUS 自己写的“把某个 PMIC GPIO 配成 normal/输出/高电平”的完整序列，可直接照抄：

```
; OplusSetPmicGpioStatus(UINT32 PmicIndex, UINT32 Gpio, UINT32 enable)  // w0,w1,w2
7E5C  入口；保存 w20=w0(PmicIndex), w19=w1(Gpio), w21=w2(enable)
7E6C..7E98  LocateProtocol(&GUID, NULL, &gPmicGpioProtocol@0x42018)
7E9C   失败 → 打印 "…gQcomPmicGpioProtocolGuid protocol failed!"
7EB4   打印 "OplusSetPmicGpioStatus PmicIndex %d Gpio %d enable %d"
7ED0   iface = [0x42018]
7EE0   iface->[0x10](PmicIndex, Gpio, 1)          ; SetCfgMode = 1  (输出)
7F08   iface->[0x70](PmicIndex, Gpio, 5)          ; PullSel   = 5  (bias-disable)
7F3C   iface->[0x58](PmicIndex, Gpio, 0)          ; SetOutDrvStr = 0 (→ hw1, low)
7F70   iface->[0x40](PmicIndex, Gpio, 0)          ; SetVoltageSource = 0 (VIN0)
7FA4   iface->[0x50](PmicIndex, Gpio, enable?1:0) ; SetOutputLevel = high/low
7FF8   iface->[0x08](PmicIndex, Gpio, 1)          ; Enable = 1
803C   ret (x0 恒为 0；各步失败只打 log、不短路)
```

注意它**没有**调用 `SetFunction`（0x44 低 4 位保持默认 0 = normal），驱动强度用的是 0（低）而不是 DT 的 3。对一颗 boost 使能脚，这两点通常都无所谓（CMOS 输入），但如果要严格对齐 DT，加 `SetFunction(idx,gpio,0)` 和 `SetOutDrvStr(idx,gpio,2)`。**[中]**

### 3.5 `PmicIndex` 是不是 SPMI SID？

- PmicDxe 在 `0x10914` 初始化时**直接从硬件枚举**：对 bus 0/1、SID 0..13 读 SPMI 侧识别块（`0x113F8(bus, sid, 0x100/0x102/0x160, len, buf)`，用 `buf[2]==0x51('Q')` 判有效），把结果写入 `0x422AC` 开始的表：`table[bus][sid]`（项 16 B），然后置 “config ready” 标志 `0x42238=1`。循环里 **写入槽位与 SID 同步推进**（`w21 += w20; w26 += w20`），故槽位号 = SID。**[中→强]**
- 外设配置解析 `0x30E90` 也按 `bus 0/1 × index 0..13` 遍历，取到的配置下标 `w20` 原样传给各外设注册函数；GPIO 注册（0x12D2C）用它写 `0x426A8[index]`，而协议实现 `0x12E1C` 正是查这张表且上限 `cmp #0xD`。**[强]**
- 结论：**`PmicIndex` 几乎可以确定就是 SPMI SID（0..13）**；SID8 → `PmicIndex=8`。仍需真机确认（见 3.9）。**[中]**

### 3.6 GPIO 编号：0 基还是 1 基？

- 实现里地址 = `描述符 base + 0x100 * gpio`，`base` 是该 PMIC GPIO 外设基址（PM8550VE 为 DT `reg=<0x8800>`），且在 `cmp num_gpios, gpio; b.ls → error` 中 `num_gpios` 是 GPIO 数（PM8550VE=8）。因此 **gpio 参数是 0 基**，DT 的 `gpio8` → 协议参数 **7**。**[中→强]**
- 这也和 Linux `pinctrl-spmi-gpio.c` 的 `PMIC_GPIO_PHYSICAL_OFFSET=1`（DT `gpioN` ↔ 内核索引 N-1）一致。**[中]**
- 真机上可用只读 `GetConfig` 区分：对某 PMIC 调 `GetConfig(idx, 7, &cfg)` 成功而 `GetConfig(idx, 8, &cfg)` 返回 DEVICE_ERROR ⇒ 该 PMIC 有 8 个 GPIO 且 0 基成立。**[强方法]**

### 3.7 最小调用序列（把 PM8550VE SID8 gpio8 配成 normal/输出/高电平）

```c
// 假设 p = 已 LocateProtocol 得到的接口指针，PIDX=8，GPIO=7
// 每个函数返回 EFI_STATUS；失败仅需打 log，不要盲信中段失败
p->SetFunction     (8, 7, 0);   // +0x60：function = normal
p->SetCfgMode      (8, 7, 1);   // +0x10：方向 = 输出
p->SetOutType      (8, 7, 0);   // +0x48：push-pull（CMOS）
p->SetOutDrvStr    (8, 7, 2);   // +0x58：API 2 → hw 3（DT drive-strength=3）
p->PullSel         (8, 7, 5);   // +0x70：bias-disable（hw 5）
// p->SetVoltageSource(8,7,0);  // +0x40：VIN0；LV(0x10) 子类型会返回 DEVICE_ERROR，可跳过
p->SetOutputLevel  (8, 7, 1);   // +0x50：输出高
p->Enable          (8, 7, 1);   // +0x08：bit7 EN=1，真正驱动引脚
```

OVP（PMIH010X SID7，`PmicIndex=7`，DT gpio11 → **10**）**必须先于** booster 使能：

```c
p->SetFunction(7,10,0); p->SetCfgMode(7,10,1); p->SetOutType(7,10,0);
p->SetOutDrvStr(7,10,2); p->PullSel(7,10,5);
p->SetOutputLevel(7,10,1); p->Enable(7,10,1);   // OVP 先开
... 再按上面 booster 序列 ...                    // booster 后开
```
关闭顺序反过来：booster 先拉低 → OVP 后拉低。**[中：顺序来自 OPLUS/Linux 的 pinctrl 命名“active/sleep” + 保护电路常理]**

### 3.8 触发时机（“进入主机模式时”）

现有主机模式初始化路径：`UsbConfigDxe` 的 `Usb30InitHost`（0x6CFC）→ `Usb30EnableVbus`（0x6034）→ `UsbPwrCtrlDxe` 的 `UsbPwrCtrlLib_SetVbusEn`（0x4B68）。**不要**简单地在任何 `SetVbusEn(1)` 时开升压，因为该调用在“对外供电/角色切换”的多种场景都会出现；更稳的做法：

1. **门控条件**：`UsbPwrCtrlLib_GetVbusDetect`（函数 @0x420C，字符串 0x7123）返回“无 VBUS”，配合 `GetTypeCPortStatus`/`GetPDStatus`（@0x4708，串 0x71BE/0x71DF）判断角色是 DFP（或至少“无外部充电器”）；
2. 仅在要给 U 盘/PE 供电的入口（例如 `EspLinuxBoot`/`PistaMini` 选中“从 U 盘启动”或 Windows 菜单时）调用一次使能；
3. 离开该入口或 `ExitBootServices` 前把 booster 拉低（避免把 5V 带进 Android/Linux，干扰 charger 检测与回灌）。

**[中：门控点是工程判断，非二进制事实]**

### 3.9 落地前必须先做的运行时探测（只读、安全）

现有构建里 **没有** PMIC/charger config DT（见附录 B），但 PmicDxe 的 SID 枚举是直接读硬件，所以 GPIO 表**可能**已被填充；被 `patch_drivers.py` NOP 掉的两个 init 子调用（0x1C9E4/0x1AF18）是“按配置镜像批量写 PMIC 寄存器”的路径，不直接等于 GPIO 注册（注册发生在 0x1570→0x1C738→0x1C634→0x30E90）。因此 **必须真机验证协议是否可用**，再谈写。**[未证]**

探测驱动逻辑（伪代码，只用只读 + 一个最安全的写序列）：

```c
Status = gBS->LocateProtocol(&gQcomPmicGpioProtocolGuid, NULL, &p);
if (EFI_ERROR(Status) || !p) { Print("no PMIC GPIO protocol: %r\n", Status); return; }

for (idx = 0; idx <= 13; idx++) {
    EFI_PM_GPIO_CONFIG cfg;
    ZeroMem(&cfg, sizeof cfg);
    st = p->GetConfig(idx, 7, &cfg);      // gpio8(0基)=7，只读
    Print("idx=%d GetConfig(gpio8)=%r\n", idx, st);
    st = p->GetConfig(idx, 8, &cfg);      // 区分 0基/1基 与 GPIO 总数
    Print("idx=%d GetConfig(gpio9)=%r\n", idx, st);
}
```
判读：
- 全部 `EFI_DEVICE_ERROR` ⇒ **协议表为空，代码路线暂时不可用**，需要先解决 PMIC config（或改走 SPMI 直接写寄存器，工作量更大）。
- 有若干 idx 成功：其中“gpio7 成功、gpio8 失败”的 idx 即 8-GPIO PMIC（PM8550VE 候选，SID 3/5/6/8 四个 VE 实例都是 8 GPIO，需结合下面指纹再定）。
- 指纹：对每个候选 idx 读 `GetConfig(idx,7)`，与“OTG booster 睡眠态”比对（`dir=output`、`level=low`、`drv=hw3`、`pull=5`、`function=0`、`vin=0`）。SID8 的 gpio8 在 pista DT 中正是 `otg_booster_en_sleep`，其它 VE 实例的 gpio8（摄像头复位/UWB 等）配置不同，可据此区分。**[中]**
- 最后再用 `GetConfig(idx,10)` 同样确认 PMIH010X 的 idx（SID7；Linux `pmih010x-gpio` of_match 表为 18 GPIO）。**[中]**

### 3.10 若协议表为空的备选（按代价升序）

1. 给 PmicDxe 补上/恢复 PMIC 配置镜像（把 SID/PPID 枚举结果或一份静态配置塞进去，让 0x30E90 能注册 GPIO 外设）。工作量中等，需要继续逆 0x43208/0x1BE18 的数据结构，且要改 `.efi`。**[未证]**
2. 用 SPMI 协议直接写 PM8550VE GPIO8 寄存器：基址 0x8F00（0x8800+7*0x100，若 0 基），写 `0x46=0x80`(EN)、`0x40|=1`(dir=out)、`0x45`(strength)、`0x42=5`、`0x44=0x80`(level high, function 0)。需要逆 `SPMI.efi` 的 `EFI_SPMI_PROTOCOL`（GUID/vtable），并做 SPMI 地址换算；风险高于路线 B，不推荐先做。**[未证]**
3. 用外部带供电 Hub（原 `docs/11` 建议）：零风险，但不满足“手机自己出 5V”的目标。

---

## 4. C：风险分析

| 风险 | 说明 | 缓解 |
|---|---|---|
| **写错 PMIC 索引**（最高危） | `PmicIndex` 若与 SID 不相等（或推导错），实际会去改另一颗 PMIC 的同一号 GPIO。从 pista DT 看，PMIC GPIO 上挂着摄像头复位（`cam_sensor_active_rst_wide/tele`）、显示电源（`dsi_vddr_en`）、UWB/BT 使能、电池 MOS（`sdischg_en`、`dischg_enable`）等。**电池 MOS 误动作可能切断电池/使设备瞬间掉电**。 | 先用 `GetConfig` 只读枚举确认；任何写之前把候选范围缩到“8 GPIO 且 gpio8 状态指纹匹配”的 idx；首次上机用 `fastboot boot`，不要 flash。 |
| **GPIO 编号差 1** | 若协议实际 1 基，`gpio=8` 对 PM8550VE（8 GPIO）会因越界返回 `EFI_DEVICE_ERROR`（安全失败）；若传 7 而实际 1 基，则操作的是 gpio7。PM8550VE@8 的 DT 只用 gpio3(激光)、gpio5(摄像头复位)、gpio8(OTG)，gpio7 在 DT 中未使用，风险较小；但**其它 PMIC 实例**的 7/8 号 GPIO 可能挂着摄像头/显示/UWB 等，不可假定无害。**必须先跑 3.9 的探测。** | 只读探测，两个编号都先 `GetConfig` 验证合法性与当前配置。 |
| **OVP 未先使能** | OVP 脚（PMIH010X gpio11）按 DT 是先 `active` 后 booster。若 booster 先开而 OVP 未开，或升压反馈异常，VBUS 可能超出 5V 打到 U 盘/对端设备。 | 严格按 OVP→booster 顺序使能，关闭反序。 |
| **充电器在插时输出 5V** | Sink 状态下输出源 VBUS 会与充电器/电脑的 VBUS 对顶，可能损坏 charger IC 或主机口。 | 用 `GetVbusDetect`/角色判断门控；只在“无外部 VBUS 且要对外供电”时使能。 |
| **>5V 风险** | 该 GPIO 只做“使能”，**不调压**：输出电压由 boost 电路的反馈分压固定（Linux 侧文档写 5.1V/1.5A）。软件误操作本身不会改变目标电压；真正的过压风险来自 OVP 缺失/硬件故障/对顶。**没有“把 5V 调到 9V”的寄存器路径可走。** | 保留 OVP；限流由硬件决定，软件不需要也不应该去改 boost 反馈。 |
| **带进 Linux/Android** | 使能后若直接启动 Android，Linux oplus 驱动会按 `otg_booster_en_sleep` 重新配置，但中间窗口的 5V 会被充电器检测看到，可能误判附件。 | 退出 UEFI 前把 booster 拉低；只在 U 盘/PE 分支使能。 |
| **改二进制/flash 不可回滚** | 该改动必然要改 PmicDxe 或新增 DXE 驱动、重打包 FV。 | 全程 `fastboot boot dist/Mu-pista.img`；不要 `fastboot flash boot_a` 直到稳定；保留原厂 boot 备份。 |
| **协议“静默失败”** | 该 API 各函数失败只返回 EFI_STATUS，不写寄存器是“安全失败”，但如果 PmicDxe 的 GPIO 描述符存在而寄存器写被 SPMI 拒绝（如 SID 不在枚举表），上层只看到 DEVICE_ERROR。 | 检查每个调用返回值并打串口 log；区分“表为空”（全部 DEVICE_ERROR）与“单步失败”。 |

---

## 5. 证据强度汇总

| 结论 | 强度 | 依据 |
|---|---|---|
| 三个驱动无 OTG/booster/OVP DT 消费代码 | 强 | 全仓 111 个 EFI strings 全扫描零命中；`qcom,otg-*` 属性名零命中 |
| QcomChargerDxeLA 的 DT 是 `/sw` 配置 DT | 强 | `/sw/oplus_chg`、`/sw/pmic/qcom-chgr-cfg/plt-common` 字符串 + `parse_chg_dt`/`DTBExtnProtocol` 代码引用；平台 DTB 无 `/sw` |
| `boost-id-pin/value` = ADC ID，不是 VBUS 使能 | 强 | 0x7D1C/0x7C44 的 ADC 读+缓存逻辑；0x6618/0x6F34 的 get_u32/get_u8；相邻 `battery-id-*` 属性 |
| GUID 值 `{4BC5C6D7-…}` | 强 | 0x3B0B8 字节；LocateProtocol 调用点 0x7E6C–0x7E98 + 失败串 0x334AA |
| 接口 14 槽、revision 0x30000、函数不传 This | 强 | 0x3B410 数据 + `.reloc`；安装函数 0x1750；消费者/实现调用点 |
| 6 个操作的偏移与寄存器语义 | 强 | 消费者调试串逐一点名 + 实现中 mask/寄存器/转换表；与 Linux pinctrl-spmi-gpio.c 常数对照 |
| `PmicIndex` = SPMI SID | 中 | 0x10914 硬件枚举循环（SID 步进/槽位同步）+ 0x30E90 按 bus×0..13 遍历 + 0x12E1C 查 14 项表 |
| gpio 参数 0 基（DT gpio8 → 7） | 中 | `base + 0x100*gpio`、`num_gpios` 越界检查、Linux PHYSICAL_OFFSET=1；可用 GetConfig 实测 |
| PMIC GPIO 表在本构建里已初始化 | 未证 | SID 枚举走硬件，但 GPIO 注册依赖 0x43208 外设表；配置镜像缺失与两个 init 被 NOP 使情况复杂，必须真机探测 |
| LV/MV 子类型假设 | 中 | 协议写 0x40/0x44/0x45/0x46 的方式对应 LV/MV 布局；PM8550VE 实际子类型需硬件确认 |

---

## 6. 建议的下一步（按顺序）

1. **只读探测（不改任何东西）**：按 §3.9 写一个最小 DXE 或临时 App，`LocateProtocol` + 遍历 `GetConfig(idx, 7/8/10)`，把结果打到串口（`SimpleTextInOutSerial`/`SerialPortDxe` 已存在）。判定：协议是否存在、`PmicIndex=8` 是否成立、gpio 0 基是否成立、PMIH010X 的 idx。
2. **门控校验**：读 `UsbPwrCtrl` 的 `VbusDetect`，确认“无外部 VBUS”的逻辑可用（用现有协议或直接读 charger 状态）。
3. **先只开 booster（跳过 OVP）做一次极短实验？不建议**；如果做，先测 VBUS 电压再插设备。更稳妥：先只开 OVP 再关，确认不影响充电/启动。
4. **正式实现**：新增 `PistaVbusDxe`（或改 `EspLinuxBoot`/`PistaMini` 启动前调用），按 §3.7 序列；只在明确要对外供电的分支使能；退出前关闭。
5. **回归**：确认 Android 默认启动、充电、USB 设备模式、重启均不受影响；再考虑 flash。

---

## 附录 A：复现命令

```bash
cd /home/Water500t/windows/pista-realme-gt7pro-uefi
D=overlay/Binaries/pista/QcomPkg/Drivers

# 1) 字符串（偏移=VMA）
strings -a -t x $D/PmicDxe/PmicDxe.efi | grep -iE "gpio|boost|otg"
strings -a -t x $D/QcomChargerDxeLA/QcomChargerDxeLA.efi | grep -iE "boost|vbus"

# 2) 反汇编（no-show-raw-insn 便于对照地址）
llvm-objdump -d --no-show-raw-insn $D/PmicDxe/PmicDxe.efi > /tmp/pmic.dis
llvm-objdump -d --no-show-raw-insn $D/QcomChargerDxeLA/QcomChargerDxeLA.efi > /tmp/chg.dis
llvm-objdump -h $D/PmicDxe/PmicDxe.efi     # 验证 file offset == VMA

# 3) GUID / 接口 原始字节
python3 - <<'PY'
import struct
b=open('overlay/Binaries/pista/QcomPkg/Drivers/PmicDxe/PmicDxe.efi','rb').read()
d=b[0x3b0b8:0x3b0c8]
d1,d2,d3=struct.unpack_from('<IHH',d,0)
print("GUID {%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}"%(d1,d2,d3,*d[8:]))
for i in range(0x78//8):
    print(hex(0x3b410+i*8), hex(struct.unpack_from('<Q',b,0x3b410+i*8)[0]))
PY

# 4) DTB 属性
dtc -I dtb -O dts -o /tmp/pista.dts overlay/Platforms/Realme/pistaPkg/FdtBlob/sm8750-realme-pista.dtb
grep -n "otg-booster\|otg-ovp\|pinctrl-names" /tmp/pista.dts
```

## 附录 B：为什么判断本 repo 没有 PMIC/charger config DT

- `Mu-Silicium/Build/pistaPkg/RELEASE_CLANGPDB/FV/FVMAIN.Fv`（9.14 MB）里扫描 `d0 0d fe ed`（FDT magic）**只有一个**，size `0x1895bf` = 1,611,199 = 平台 DTB；`dist/SILICIUM_UEFI.fd` 里 0 个。
- 该 DTB 无 `/sw`、`/pm` 节点；`gpio.sp`/`sw-config`/`pmic-sid`/`boost-id` 等字符串全部不存在。
- `QcomChargerDxeLA` 在 0xC890 打印 “Locate DTBExtnProtocol failed”，在 0x5830 用 `/sw/oplus_chg`，在 0x14F0C 用 `/sw/pmic/qcom-chgr-cfg/plt-common`；这些都指 XBL 配置 DT。
- 结论：QcomChargerDxeLA 的充电策略/boost-id 解析在本 port 基本不会成功（这也解释了为什么 `tools/patch_drivers.py` 要 NOP 它的协议回调）；PmicDxe 的 GPIO 注册则走硬件 SID 枚举，仍需真机确认。

## 附录 C：`PmicDxe.patched.efi` 与本报告相关的差异

`patch_drivers.py` 对 PmicDxe 的 5 处 hunk（文件偏移）：

| 偏移 | 原字节 | 补丁 | 说明 |
|---|---|---|---|
| 0x0041B4 | `0c620094` | `1f2003d5` (NOP) | 跳过 PMIC init 子调用 0x1C9E4（按配置镜像写 PMIC 寄存器） |
| 0x0041BC | `575b0094` | `1f2003d5` (NOP) | 跳过子调用 0x1AF18 |
| 0x009754 | — | `mov w0,wzr;ret` | EFI_DeadBatteryCheck 直接返回 |
| 0x01C35C | — | `mov w0,wzr;ret` | SDAM boot error 检查跳过 |
| 0x027A70 | — | `mov w0,#0` | 跳过某寄存器写循环 |

已验证：0x3B0B8（GUID）、0x3B410（接口）、0x3BB80（字段表）、0x7E5C–0x803C（`OplusSetPmicGpioStatus`）、0x1750–0x1964（协议安装）在 `.efi` 与 `.patched.efi` 中**逐字节相同**。因此本报告所有协议结论对固件实际使用的 `.patched.efi` 同样成立；两个 NOP 影响的是 PMIC 配置寄存器写入路径，可能影响 GPIO 表初始化，需按 §3.9 验证。
