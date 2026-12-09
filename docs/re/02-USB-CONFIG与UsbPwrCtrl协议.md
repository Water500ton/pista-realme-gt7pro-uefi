# realme GT7 Pro（pista / SM8750）Mu-Silicium UEFI：UsbConfigDxe USB_CONFIG 协议逆向（Type-C Host / VBUS）

- 分析对象（只读）：
  - `overlay/Binaries/pista/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.efi`（及实际打包的 `.patched.efi`）
  - `overlay/Binaries/pista/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.efi`
  - `Mu-Silicium/Silicon/Qualcomm/QcomPkg/Include/Protocol/{EFIUsbDevice.h,EFIUsbEx.h,EFIUsbfnIo.h}`
- 分析日期：2026-11-30
- 约束：未修改 repo 内任何文件，仅新增本报告 `/home/Water500t/windows/usbcfg-re.md`。
- 工具：`llvm-objdump 23.1.5`（`-d --triple=aarch64`）、`strings`、`python3`（自写 ADRP/ADD/LDR 解析、PE 段/`.reloc` 解析、GUID 与头文件匹配）。
- 证据强度记号：**[强]** = 反汇编/原始字节/结构直接证明；**[中]** = 多处间接证据交叉，仍建议真机复核；**[弱]** = 依赖命名/推断；**[未证]** = 现有文件无法确定；**[外]** = 外部第三方项目公开资料，仅作旁证，未经本机确认。

> 段映射（已验证，`llvm-objdump -h`）：这两个 PE 的 `.text`/`.data`/`.reloc` 的 **文件偏移 == VMA**：
> `UsbConfigDxe.efi`：`.text` 0x1000–0x13000、`.data` 0x13000–0x15000、`.reloc` 0x15000–0x16000；
> `UsbPwrCtrlDxe.efi`：`.text` 0x1000–0x8000、`.data` 0x8000–0x9000。
> 下文所有地址可直接用于 hex 编辑器 / `objdump`。
> 另：`UsbConfigDxe.patched.efi` 与 `UsbConfigDxe.efi` 仅差 3 字节（文件偏移 0x4BB0/0x4BB1/0x4BB3，位于 ExitBootServices 处理函数 0x4B4C 内），**本报告涉及的 GUID、模板、函数全部逐字节相同**，结论对实际加载的 `.patched.efi` 同样成立。[强]

---

## 0. 结论速览

| 问题 | 结论 | 强度 |
|---|---|---|
| A. `EFI_USB_CONFIG_PROTOCOL` GUID | `{E722B03F-B250-42CE-8EBD-5BD51812D037}`，位于 `UsbConfigDxe.efi` **文件偏移 0x130E8**（16 字节）。由 UsbConfigInit 通过 `gBS->InstallMultipleProtocolInterfaces` 安装（错误串 “Failed to install USB_CONFIG protocol”）。 | 强 |
| A. 接口结构 | `+0x00` = `0x00020001`（版本/标识）；`+0x08` 起 **16 个函数指针（methods[0..15]）**；`+0x88` = `UINT32 Selector`、`+0x8C` = `UINT32 Mode`；`+0x90` 保留；`+0x98` 起 **扩展 11 个函数指针 + 1 个 NULL**；总长 **0xF8**。函数调用约定：**第一个参数 This = 接口指针**，其余按 AAPCS64；多数包装函数内部会丢弃 This。 | 强（布局/偏移）/ 中（个别槽命名） |
| A. 强制 host/DFP | **`methods[9]`（接口 +0x50）= UsbConfigStartController(This, Selector/CoreNum, ModeType)**。`Mode=1` = **HOST/DFP**，`Mode=4` = **DEVICE/UFP(Function)**；别名 8→1（host）、0x10→4（device）；`0x10000` = idle。`CoreNum` 只能是 0。 | 强 |
| A. EnableVbus | **`methods[17]`（接口 +0xA0）= UsbEnableVbus(This, CoreNum)**，CoreNum=0。其内部最终调用 **UsbPwrCtrl 协议的 +0x50 SetVbusEn(port, 1)**（0x6CFC→0x6034→UsbPwrCtrlDxe 0x4B68）。**注意：固件自己的 host 启动流程不会调用它**（`UsbStartController` 内无任何 SetVbusEn 调用），必须由外部显式调用。 | 强（调用链）/ 未证（pista 上是否真出 5V） |
| A. GetVbusState/Detect | USB_CONFIG `methods[16]`（+0x98）= `GetUsbVbusState(This, CoreNum, UINT32 *State)`；另外 **UsbPwrCtrl 协议 +0x10 = GetVbusDetect(port, BOOLEAN*)**、`+0x18 = GetVbusSourceOK(port, BOOLEAN*)`。 | 强 |
| B. 最小序列 | `LocateProtocol(USB_CONFIG)` → 读 `+0x8C` 确认当前模式 → `methods[9](iface, 0, 1)`（切 host）→ `methods[17](iface, 0)`（开 VBUS）→ `methods[16](iface,0,&st)` / UsbPwrCtrl `GetVbusDetect` 验证。**不需要**先 InitHost/ResetUsb；`ConfigUsb` 也不是必需。 | 中–强 |
| C. 是否自动切角色 | **是**。UsbConfigInit 末尾用 `CreateEvent + SetTimer` 建了一个 **周期 100 ms** 的定时事件（notify = 0x4740），轮询 Type-C 端口状态后自动 `UsbStartController/StopController`、并调用内部 `UsbConfigPortsSetSimulate()` 强制 DFP/UFP 角色。触发依赖：UsbPwrCtrl 协议（GUID 见 §2.5）报出的端口状态，不是中断。 | 强（机制）/ 中（完整决策逻辑） |
| D. 主要风险 | `methods[9]` 会 **停止并断开当前 USB 控制器/驱动**（device 模式下会打断 fastboot/USBFn 会话），可能阻塞（建议 60 s watchdog）；在 device 模式或充电器在位时调用 `EnableVbus` 有回灌风险；重复调用会在 host/peripheral 句柄上重复安装 USB_CONFIG。 | 中 |

**一句话**：Type-C 角色切换和 VBUS FET 开关在固件里是两个独立入口——切 host 用 `iface->methods[9](iface,0,1)`（+0x50），开 VBUS 用 `iface->methods[17](iface,0)`（+0xA0，内部走 UsbPwrCtrl→charger 的 SetVbusEn）；`UsbStartController` 自己**不会**开 VBUS，这解释了“升压脚已拉高、角色仍是 device/无 5V”的现象。自带的 100 ms 轮询只在 Type-C 端口状态变化（attach/detach）时切角色，且依赖 UsbPwrCtrl/charger 的端口检测结果。

---

## 1. 环境与定位方法

1. 用 `llvm-objdump -h` 确认段映射 == 文件偏移（见文首）。
2. 用 `strings -a -t x -n 4` 取调试字符串表；驱动把 `DEBUG((...))` 的 `__func__`/`__FILE__` 以及断言文本都放在 `.text` 尾部（0xE3BD–0x13000），这给函数识别提供了极强线索。
3. 自写 `python3` 解析器：逐条解析 `llvm-objdump -d` 文本，跟踪 `ADRP xN,page` + `ADD xN,xN,#imm` / `LDR xN,[xN,#imm]` / `LDR xN, literal`，得到每个 PC 的“绝对地址引用”，据此做 xref（找字符串引用、`.data` GUID 引用、vtable 安装点）。
4. GUID 反查：把 `.data` 中 16 字节对齐的 GUID 全部枚举，与 `Mu-Silicium` / `edk-mde` 头文件（11605 个）里的 `gXxxGuid = {0x...}` 定义做字节级匹配（命中 1188 个已知名字）。
5. 调用约定确认：用 `gBS` 偏移表（`EFI_BOOT_SERVICES`：`+0x50 CreateEvent`、`+0x58 SetTimer`、`+0x68 SignalEvent`、`+0x70 CloseEvent`、`+0x140 LocateProtocol`、`+0x148 InstallMultipleProtocolInterfaces`、`+0x170 CreateEventEx`）核对每一个间接调用点；`gBS` 全局由 `MdePkg` `UefiBootServicesTableLib` 构造函数（本文件 0x26AC）`gBS = gST->BootServices` 写入 .data 0x146F0，已核对。

---

## 2. A：`EFI_USB_CONFIG_PROTOCOL`（QcomUsbConfig）

### 2.1 GUID 与定位依据

**GUID = `{E722B03F-B250-42CE-8EBD-5BD51812D037}`；文件偏移 = 0x130E8（.data，VMA 0x130E8）**。原始字节：

```
3F B0 22 E7 50 B2 CE 42 8E BD 5B D5 18 12 D0 37
```

定位依据（全部 [强]）：

1. **安装点**：UsbConfigInit（函数 0x3D64）中 `gBS->InstallMultipleProtocolInterfaces(&handle@0x143F0, &GUID@0x130E8, iface@0x14408, NULL)`（指令 0x3E58–0x3E78：`adrp x1,0x13000; add x1,x1,#0xE8`，随后 `[gBS+0x148]` 间接调用）。失败分支打印字符串 0xF8CB：`"%a: UsbConfigInit: Error - Failed to install USB_CONFIG protocol"`（0x4034 分支）。[强]
2. **同一 GUID 的第二个安装点**：UsbStartController 在 host/peripheral 客户端句柄上再次安装（peripheral: 0x45B4–0x45D8，handle@0x142C8，iface@0x142E0，错误串 0xFF3B “Peripheral Client Handle”；host: 0x464C–0x466C，handle@0x142C0，同一 iface@0x142E0，错误串 0xFFF1 “Host Client Handle”）。[强]
3. **消费者**（LocateProtocol 该 GUID 的其它驱动，`overlay/Binaries/...` 内按 16 字节精确命中，偏移为各文件内 hex 偏移）：
   - `UsbBusDxe.efi` @0x120B8（用于 `UsbBusSetWoLState/GetWoLState`，见 §2.4）
   - `UsbInitDxe.efi` @0x5078（depex 中第一个依赖 GUID 也是它：`UsbInitDxe.depex` 偏移 1 起 16 字节相同）
   - `UsbfnDwc3Dxe.efi` @0x16098（device 侧：`UsbFnDriverBindingStart: Unable to open USB Config Protocol`）
   - `XhciDxe.efi` @0x140C8（host 侧：`XhcDriverBindingStart: failed to locate UsbConfig protocol`）
   - `XhciPciEmulation.efi` @0x8088
   [强]
4. 外部第三方项目 q1n1（对另一台 Qualcomm 机器的同族 UsbConfigDxe）使用完全相同的 GUID 与 “revision 0x20001 / +0x50 role callback” 布局，可作旁证。[外]

### 2.2 接口结构（总长 0xF8，模板在 .data 0x14118）

协议接口不是纯 vtable：它内嵌了 `Selector/Mode` 状态字段。**接口模板**位于 `UsbConfigDxe.efi` 文件 0x14118–0x1420F（0xF8 字节），由 `CopyMem(iface, 0x14118, 0xF8)` 复制到：
- 全局实例：`iface = 0x14408`（`CopyMem` 调用点 0x3DF4，目标 0x143E8+0x20）
- 控制器实例：`iface = 0x142E0`（`CopyMem` 调用点 0x3EA0，目标 0x142C0+0x20；该实例被 host 句柄 0x142C0 与 peripheral 句柄 0x142C8 共用）

| 偏移 | 模板值（文件 0x14118+off） | 语义（证据） | 强度 |
|---|---|---|---|
| +0x00 | `0x00020001` | 版本/标识；外部项目断言 `revision == 0x20001`（低 32 位 = 0x00020001） | 强（值）/中（语义） |
| +0x08 | fn 0x1530 | **methods[0] GetCoreBaseAddr(This, UINT32 CoreType, UINT64 *Base)** → 0x3708；错误串 “GetCoreBaseAddr: Error - BaseAddr is NULL / unsupported USB core type” | 强 |
| +0x10 | fn 0x153C | **methods[1] ConfigUsb(This, UINT32 Mode, UINT32 CoreNum=0)** → 0x37E8；第二参数必须为 0（非 0 打印 “ConfigUsb: Error - Invalid CoreNum passed”）；Mode==4 → `UsbCoreIfc->InitDevice`，否则 → `UsbCoreIfc->InitHost` | 强 |
| +0x18 | fn 0x1548 | **methods[2] ResetUsb(This, UINT32 CoreType)** → 0x39C4；只接受 CoreType==5（`UsbCoreIfc->Reset`） | 强 |
| +0x20 | fn 0x1554 | **methods[3] = 桩**：直接 `return EFI_UNSUPPORTED`（0x8000...0003） | 强 |
| +0x28 | fn 0x155C | **methods[4] GetSSUsbFnConfig(This, ...)** → 0x3BC8；内部用 `This->Selector`（`[x0+0x88]`）当 core 号 | 中 |
| +0x30 | fn 0x159C | **methods[5] UsbConfigGetConnStatus(This, ...)** → 0x546C（lib `GetUsbFnConnStatus`）；调试 `__func__` = “UsbConfigGetConnStatus” | 强 |
| +0x38 | fn 0x15E8 | **methods[6] GetUsbHostConfig(This, ...)** → 0x3C48；错误串 “GetUsbHostConfig: Error - CoreType is NULL / CoreNum is %d, but expect…” | 强 |
| +0x40 | fn 0x15F8 | methods[7]：→ 0x531C，`*(BYTE*)arg = 1; return EFI_SUCCESS`（疑似 `GetUsbFnConnStatus` 简化实现） | 弱 |
| +0x48 | `0` | NULL | 强 |
| **+0x50** | fn 0x1604 | **methods[9] UsbConfigStartController(This, UINT32 CoreNum, UINT32 ModeType)= 角色切换入口** → 0x4470（见 §2.3）；调试 `__func__` = “UsbConfigStartController” | 强 |
| +0x58 | fn 0x164C | methods[10] UsbConfigStopController(This, CoreNum, ModeType) → 0x4CEC | 强 |
| +0x60 | fn 0x1694 | methods[11] EnterLPM(This, CoreNum) → 0x3AC0 | 强 |
| +0x68 | fn 0x16A0 | methods[12] ExitLPM(This, CoreNum) → 0x3B40 | 强 |
| +0x70 | fn 0x16AC | methods[13] **UsbConfigToggleMode(This, CoreNum)** → 0x51A8（host↔device 自动反向；见 §2.3） | 强 |
| +0x78 | fn 0x16F4 | methods[14] UsbConfigGetCoreCount(This, UINT32 *Count) → 0x532C | 强 |
| +0x80 | fn 0x1768 | methods[15] UsbConfigGetSupportedMode(This, ?, UINT32 *Mode) → 0x5374 | 强 |
| +0x88 | `0x0000000400000000` | **`UINT32 Selector`**（低 32 位；全局实例初始化后被写成 1，控制器实例写 0） | 强 |
| +0x8C | 同上高 32 位 = 4 | **`UINT32 Mode`**：1=HOST/DFP，4=DEVICE/UFP(Function)，2=?、0x10000=idle；UsbStartController 用 `stp wzr, w20, [0x14368]` 写 (Selector=0, Mode=w20) | 强 |
| +0x90 | `0` | 保留 | 强 |
| +0x98 | fn 0x17E0 | **methods[16] GetUsbVbusState(This, UINT32 CoreNum, UINT32 *State)** → 0x556C（`__func__` = “GetUsbVbusState”，内部用 `UsbCoreIfc->GetVbusStatus`；CoreNum 必须 0） | 强 |
| **+0xA0** | fn 0x17EC | **methods[17] UsbEnableVbus(This, UINT32 CoreNum)** → 0x56CC（`__func__` = “UsbEnableVbus”，`UsbCoreIfc->EnableVbus`；CoreNum 必须 0；平台类型 0xF/0x1D（RUMI/CLS 仿真）直接返回 UNSUPPORTED） | 强 |
| +0xA8 | fn 0x17F4 | methods[18] PollSSPhyTraining(This, CoreNum) → 0x57E8 | 强 |
| +0xB0 | fn 0x17FC | methods[19] AdvanceSSCmplPattern(This, CoreNum) → 0x593C | 强 |
| +0xB8 | fn 0x1804 | methods[20] GetWoLState(This, UINT32 *State) → 0x5A3C（桩：返回 0，不写 *State；本 SoC 无 WoL） | 强 |
| +0xC0 | fn 0x180C | methods[21] SetWoLState(This, UINT32 State) → 0x5A44（桩：返回 0） | 强 |
| +0xC8 | fn 0x1814 | methods[22]（配置/变量读取类：按索引取 `UsbConfigPrimaryPort` 等配置名，调用 [0x14750] 的 +0x48 getter） | 弱 |
| +0xD0 | fn 0x18AC | methods[23]（同上，另一索引） | 弱 |
| +0xD8 | fn 0x1944 | methods[24] | 未证 |
| +0xE0 | fn 0x1960 | methods[25] | 未证 |
| +0xE8 | fn 0x19B8 | methods[26] | 未证 |
| +0xF0 | `0` | NULL | 强 |

> 与 A16 版（外部项目）的差异：A16 版接口只有 0x90 字节（16 个方法 + selector/mode）。pista 这套 UsbConfigDxe 是**更新版**，在 +0x90 之后又追加了 12 个槽（0x98–0xF0），但 **+0x00/+0x08…+0x8C 的 ABI 完全一致**（这也是外部项目 `methods[9] == +0x50` 的断言与本文件逐字节吻合的原因）。[强]

### 2.3 调用约定与关键函数

**调用约定**：所有 `methods[i]` 都是 `EFIAPI`（AAPCS64），**第 0 参 = This = 接口指针**（消费者 UsbBusDxe 就是这样调的：`x0 = iface; x1 = &state; blr [iface+0xB8]`）。注意 pista 驱动里绝大多数包装函数内部**不检查 This**（只有 methods[4] 用 `This->Selector`），因此用 LocateProtocol 得到的任一实例指针都可以调用，但建议用第一个（全局实例）。[强]

#### 2.3.1 `methods[9] @+0x50`：强制 HOST/DFP（= UsbConfigStartController）

包装 0x1604：`(This, w1, w2) → UsbStartController(w0=w1, w1=w2)`，实现 0x4470。核心逻辑（[强]）：

1. `CoreNum` 必须为 **0**；非 0 打印 `"UsbStartController: Error - Core %d. ModeType %d."` 并返回 `EFI_INVALID_PARAMETER`（`cbnz w0` 分支 0x44C8）。
2. ModeType 归一化（0x44FC–0x4524）：
   - `ModeType == 8  → 内部 mode = 1`（**HOST/DFP**）
   - `ModeType == 0x10 → 内部 mode = 4`（**DEVICE/UFP/Function**）
   - `ModeType == 1 或 4` → 直接作为内部 mode
   - 其它值 → 错误返回。
3. 若已运行其它模式，先 `UsbStopController` 停掉；把 `(Selector=0, Mode=内部mode)` 写回接口 `+0x88/+0x8C`（0x4590）。
4. **Host 分支（内部 mode==1，0x463C）**：在固定句柄 0x142C0 上 `InstallMultipleProtocolInterfaces(USB_CONFIG, iface@0x142E0)`，并 **`gBS->ConnectController(0x142C0, NULL, NULL, NULL, TRUE)`**（0x469C）——即触发 XhciDxe 绑定、启动 XHCI host 控制器。
   **Device 分支（内部 mode==4，0x45A8）**：在句柄 0x142C8 上安装并 ConnectController，触发 UsbfnDwc3Dxe 绑定（USB Function）。
5. 角色切换时还会调用内部 `UsbConfigPortsSetSimulate(selector, event)`（0x743C）强制 Type-C 角色：
   - host 分支 → `event=1` → 置 `[0x14824]=1` → 0x75AC 查询时把 Data Role 强制为 **2 = DFP(HOST)**
   - device 分支 → `event=2` → 置 `[0x14828]=1` → 强制 **1 = UFP(DEVICE)**
   这些“模拟标志”不会被自动清除（每次 SetSimulate 才清零），因此强制角色会**保持**，除非下一次角色切换。[强]

#### 2.3.2 `methods[13] @+0x70`：UsbConfigToggleMode(This, CoreNum)

0x51A8：读当前 `Mode`（`[0x1436C]`）；`Mode∈{1,2}` → 切到 device（内部 4，配置 0x10）；`Mode==4` → 切到 host（内部 1，配置 8）；`Mode==0x10000`（idle）或其它 → 错误。切换前先 `UsbStopController(0, Mode)`。可作为“不关心当前状态地反向切到 host”的替代入口，但反汇编显示它依赖当前 state，**不如 methods[9] 直接可靠**。[强]

#### 2.3.3 `methods[17] @+0xA0`：UsbEnableVbus(This, CoreNum=0)（**VBUS FET 的真正入口**）

0x56CC → `gUsbCoreIfc[0]->EnableVbus()`（`[0x142D0]+0x28`）。对 SSUSB1 类核心，`EnableVbus` = Usb30EnableVbus（0x6CFC）：

1. `EnableVbus()` → 0x6034(port=0)（0x6D1C 唯一调用点）
2. 0x6034：平台类型 == 0x1D（CLS 仿真）→ 直接返回成功；否则 `LocateProtocol(&UsbPwrCtrlGuid@0x131E8, NULL, &0x147F0)`，然后调用 **UsbPwrCtrl 协议 `+0x50` = `SetVbusEn(port=0, Enable=1)`**（0x6098–0x60B0）。
3. UsbPwrCtrlDxe 侧 `SetVbusEn` @0x4B68：先做端口校验，再按端口配置结构 `[0x8428]+port*0xC8` 的 `+0x50`（充电端口类型）分派：type2 → 调 `[..+0x58]` 充电器句柄的 0x546C(handle, enable)；type3/type1 → 其它充电器回调；未知类型 → `EFI_UNSUPPORTED`。**即这一步就是“告诉充电器/PMIC 打开 VBUS FET”**。

关键负面证据：**UsbStartController（0x4470–0x4738）内没有任何 SetVbusEn / EnableVbus 调用**；整个 UsbConfigDxe 里对 0x6034 的唯一调用在 Usb30EnableVbus 内，而 Usb30EnableVbus 只通过 `UsbCoreIfc` 函数表被 `UsbEnableVbus` 调起；`UsbEnableVbus`（0x56CC）在驱动内部**没有任何调用者**（只挂在协议 +0xA0 上）。所以：**切 host ≠ 开 VBUS；必须显式调用 methods[17]**。[强]

> 与上一份报告（`vbus-boost-re.md`）的衔接：该报告已定位 `Usb30InitHost → Usb30EnableVbus → UsbPwrCtrlLib_SetVbusEn @0x4B68`；本次补充的是：这条链的**唯一外部入口就是 USB_CONFIG methods[17]（+0xA0）**，固件不会在 host 启动时自动走它。

#### 2.3.4 `methods[16] @+0x98`：GetUsbVbusState(This, CoreNum, UINT32 *State)

0x556C：`CoreNum` 必须 0（否则 “GetUsbVbusState: Error - Invalid CoreNum passed”）；平台类型 0xF/0x1D 返回 UNSUPPORTED；否则调 `UsbCoreIfc->GetVbusStatus()`；对 CoreType 5 → Usb30GetVbusSt（0x6C18）→ `LocateProtocol(UsbPwrCtrlGuid)` → `UsbPwrCtrl->+0x18 GetVbusSourceOK(port=0, out)`。[强（调用链）/中（具体返回值编码）]

### 2.4 USB_CONFIG 的其它消费者用法（交叉验证 ABI）

- **UsbBusDxe**（`UsbBusDxe.efi`，GUID @0x120B8，LocateProtocol 于 0x2B7C；接口存于 0x123A0）：
  - 0x2BF4 `UsbBusSetWoLState(UINT32 State)`：`x0=iface; w1=State; blr [iface+0xC0]`（methods[21] SetWoLState 桩）[强]
  - 0x2C50 `UsbBusGetWoLState()`：`x0=iface; x1=&local; blr [iface+0xB8]`（methods[20] GetWoLState 桩）[强]
  → 证实 “This + 参数” 的调用约定与 +0xB8/+0xC0 槽位。
- **UsbInitDxe**：depex 依赖 USB_CONFIG（`UsbInitDxe.depex` 第 1 项即此 GUID），EFI 内 @0x5078 处 LocateProtocol。[强]
- **UsbfnDwc3Dxe / XhciDxe**：分别在 device/host 绑定时 open/locate 该协议（错误串见上）。[强]

### 2.5 同一 `.data` 中被定位的其它协议 GUID（便于写 app 时复用）

| 文件偏移 | GUID | 名字（头文件匹配） | 用途 |
|---|---|---|---|
| 0x130E8 | `{E722B03F-B250-42CE-8EBD-5BD51812D037}` | **EFI_USB_CONFIG_PROTOCOL（QcomUsbConfig）** | 本报告主角 |
| 0x131E8 | `{E07DF17E-E79E-4150-9378-50623A14994A}` | **Power Control USB 协议（UsbPwrCtrlDxe 提供/安装点 0x1564，接口 0x80E8）** | Type-C 端口状态 / VBUS 检测 / SetVbusEn |
| 0x131D8 | `{157A5C45-21B2-43C5-BA7C-822FEE5FE599}` | gEfiPlatformInfoProtocolGuid | 取平台类型（写 0x146A0） |
| 0x130F8 | `{B0760469-970C-487A-A4B5-28DB7B45CEF1}` | gEfiChipInfoProtocolGuid | 取 chip version（写 0x146B4） |
| 0x13218 | `{6EDC8A6D-2663-43CD-90FF-4621FFD10DF5}` | gChargerExProtocolGuid | UsbConfigInit 里查询充电器状态 |
| 0x13208 | `{EB97088E-CFDF-49C6-BE4B-D906A5B20E86}` | gEfiAcpiSdtProtocolGuid | 注册 ProtocolNotify（ACPI SDT 就绪后更新 USB ACPI 表） |
| 0x13138 | `{B5062BE7-170B-4A32-BE21-689262FF4399}` | gEfiKernelProtocolGuid | [0x14750]/[0x14748] 子接口来源（配置/变量 getter） |
| 0x13028 | `{27ABF055-B1B8-4C26-8048-748F37BAA2DF}` | gEfiEventExitBootServicesGuid | ExitBootServices 事件组 |
| 0x13048 | `{1C0CFFCE-FC8D-4E44-8C78-9C9E5B530D36}` | gUsbControllerInitGuid | 事件组（触发 UsbStartDevice） |
| 0x13158 | `{5B1B31A1-9562-11D2-8E3F-00A0C969723B}` | gEfiLoadedImageProtocolGuid | 用于取本驱动 ImageHandle |

**UsbPwrCtrlDxe 协议接口**（`UsbPwrCtrlDxe.efi` .data 0x80E8，revision `0x00010003`；GUID 在 0x8068，安装于 0x1564）：

| 偏移 | 函数（`__func__` 字符串证据） | 签名 |
|---|---|---|
| +0x00 | Revision = `0x00010003` | — |
| +0x08 | （无字符串；写 port count + 端口信息指针） | `Init(UINT32 *PortCount, VOID **PortInfo)` |
| +0x10 | UsbPwrCtrlLib_GetVbusDetect | `GetVbusDetect(UINT8 Port, BOOLEAN *Detected)` |
| +0x18 | （无字符串；GetVbusSourceOK 唯一剩余候选） | `GetVbusSourceOK(UINT8 Port, BOOLEAN *Ok)` |
| +0x20 | UsbPwrCtrlLib_GetHSUsbChgPortType | `GetHSUsbChgPortType(UINT8 Port, UINT32 *Type)` |
| +0x28 | UsbPwrCtrlLib_GetUsbIDStatus | `GetUsbIDStatus(UINT8 Port, UINT32 *Status)` |
| +0x30 | UsbPwrCtrlLib_GetTypeCPortStatus | `GetTypeCPortStatus(UINT8 Port, TYPEC_PORT_STATUS *Status)` |
| +0x38 | UsbPwrCtrlLib_GetPDStatus | `GetPDStatus(UINT8 Port, PD_STATUS *Status)` |
| +0x40 | UsbPwrCtrlLib_SetSnkMaxInputCurrent | `SetSnkMaxInputCurrent(...)` |
| +0x48 | UsbPwrCtrlLib_SetSrcMaxOutputCurrent | `SetSrcMaxOutputCurrent(...)` |
| **+0x50** | **UsbPwrCtrlLib_SetVbusEn（实现 0x4B68）** | **`SetVbusEn(UINT8 Port, UINT8 Enable)`** |
| +0x58 | UsbPwrCtrlLib_SetVconnEn（实现 0x4CAC） | `SetVconnEn(UINT8 Port, UINT8 Enable)` |
| +0x60/+0x68 | 桩（return 0） | — |

（上一份 `vbus-boost-re.md` 独立得到 “`UsbPwrCtrlLib_SetVbusEn` @0x4B68，签名 (UINT8 Port, UINT8 Enable)” —— 与本表 +0x50 完全一致，互为交叉验证。）[强]

---

## 3. B：从 UEFI application 把 CoreNum=0 切到 host 并打开 VBUS

### 3.1 前置条件

1. 运行在 DXE boot services（不要 ExitBootServices 之后）；`TPL_APPLICATION`。
2. UsbConfigDxe 必然已加载（depex = TRUE），其全局 USB_CONFIG 实例在 `UsbConfigInit`（由 DriverEntryPoint 调用）里安装完成——因此在 UEFI Shell / 自写 app 里 `LocateProtocol` 一定能拿到至少 1 个实例。[强]
3. 先 **读** 实例状态再决定是否切换：`*(UINT32*)((UINT8*)iface+0x8C)` 是当前 Mode：
   - `1` = 已在 HOST/DFP（此时 methods[9] 可能直接返回成功而不重启，取决于内部 [0x14790] 标志——0x454C 分支）；
   - `4` = DEVICE/UFP(Function)（需要切换）；
   - `0x10000` = idle（未启动）。
4. 切 host 会**停止/断开当前 USB 控制器**（若当前是 device 模式，fastboot/USBFn 会话会断）；建议先 `gBS->SetWatchdogTimer(60, 0, 0, NULL)` 并在结束后关掉（外部项目实测该方法可能阻塞）。
5. **CoreNum 只能是 0**（methods[9] 明确拒绝非 0；`ConfigUsb` 第二参数也必须是 0）。
6. 不需要先 `InitHost`：host 启动由 methods[9] 内部的 Install+ConnectController 完成；`ConfigUsb`（methods[1]，Mode=8→InitHost、Mode=4→InitDevice）是库层初始化，**不是**必要前置（调它反而可能重复初始化硬件）。`ResetUsb`（methods[2]）也不需要，除非上次切换失败导致 core 卡死（不是第一选择）。[中]

### 3.2 最小调用序列（伪代码）

```c
// 0) （可选）先确认 PMIC boost 使能已就绪：PM8550VE(SID8) gpio8 = high（前一份报告已实现）
// 1) 定位协议
EFI_GUID gQcomUsbConfig = {0xE722B03F,0xB250,0x42CE,{0x8E,0xBD,0x5B,0xD5,0x18,0x12,0xD0,0x37}};
VOID *iface = NULL;
Status = gBS->LocateProtocol(&gQcomUsbConfig, NULL, &iface);
if (EFI_ERROR(Status) || !iface) return Status;

// 2) 版本/能力检查（可选但强烈建议）
UINT64 rev = *(UINT64*)iface;                 // 期望 0x00020001
VOID *startController = *(VOID**)((UINT8*)iface + 0x50);   // methods[9]
VOID *enableVbus      = *(VOID**)((UINT8*)iface + 0xA0);   // methods[17]
if (rev != 0x00020001ULL || !startController) return EFI_UNSUPPORTED;

// 3) 读当前模式
UINT32 mode = *(volatile UINT32*)((UINT8*)iface + 0x8C);   // 1=HOST 4=DEVICE(占位即可)

// 4) 切 HOST/DFP（CoreNum=0, ModeType=1；用 8 等价，内部归一化为 1）
typedef EFI_STATUS (EFIAPI *START_CONTROLLER)(VOID*, UINT32, UINT32);
Status = ((START_CONTROLLER)startController)(iface, 0, /*ModeType HOST*/ 1);
if (EFI_ERROR(Status)) return Status;

// 5) 开 VBUS FET（内部 → UsbPwrCtrl SetVbusEn(0,1) → charger）
typedef EFI_STATUS (EFIAPI *ENABLE_VBUS)(VOID*, UINT32);
if (enableVbus) {
  Status = ((ENABLE_VBUS)enableVbus)(iface, 0);    // CoreNum=0
  // 允许失败/忽略前先记录，然后继续验证
}

// 6) 复核：等 ~100–500 ms（gBS->Stall 或轮询），读 USB_CONFIG 的 GetUsbVbusState
typedef EFI_STATUS (EFIAPI *GET_VBUS_STATE)(VOID*, UINT32, UINT32*);
UINT32 vbusState = 0xFFFFFFFF;
Status = ((GET_VBUS_STATE)(*(VOID**)((UINT8*)iface+0x98)))(iface, 0, &vbusState);

// 7) 复核（第二渠道，推荐）：UsbPwrCtrl 协议
EFI_GUID gUsbPwrCtrl = {0xE07DF17E,0xE79E,0x4150,{0x93,0x78,0x50,0x62,0x3A,0x14,0x99,0x4A}};
VOID *pwr = NULL;
if (!EFI_ERROR(gBS->LocateProtocol(&gUsbPwrCtrl, NULL, &pwr))) {
  UINT64 prev = *(UINT64*)pwr;                  // 期望 0x00010003
  typedef EFI_STATUS (EFIAPI *GET_DETECT)(UINT8, BOOLEAN*);
  typedef EFI_STATUS (EFIAPI *SET_VBUS)(UINT8, UINT8);
  BOOLEAN det = FALSE;
  ((GET_DETECT)(*(VOID**)((UINT8*)pwr+0x10)))(0, &det);      // GetVbusDetect(0)
  // 若 USB_CONFIG methods[17] 失败，可退化为直接：SetVbusEn(0,1)
  // ((SET_VBUS)(*(VOID**)((UINT8*)pwr+0x50)))(0, 1);
}
// 8) 关 watchdog；轮询/等待 XHCI 枚举 U 盘（XhcDriverBindingStart 会绑定 host 句柄）
```

### 3.3 模式/常量对照表（pista 专用）

| 用词 | 值 | 说明 |
|---|---|---|
| 内部 Mode（接口 +0x8C） | `1` = HOST/DFP；`4` = DEVICE/UFP(Function)；`2` = 过渡；`0x10000` = idle | UsbStartController 写回、Toggle 读取、0x75AC 打印都用它 [强] |
| ModeType（methods[9] 第 2 参） | `1`→内部1(host)；`4`→内部4(device)；`8`→内部1(host)；`0x10`→内部4(device) | 0x44FC–0x4524 归一化 [强] |
| 强制角色标志（内部） | SetSimulate(1) ⇒ DFP/HOST；SetSimulate(2) ⇒ UFP/DEVICE | 0x743C + 0x75AC override，[0x14824]/[0x14828] [强] |
| CoreNum | 只能 0 | methods[9]/[13]/[16]/[17] 均如此 [强] |
| USB_CONFIG revision | `0x00020001` | +0x00 [强] |
| UsbPwrCtrl revision | `0x00010003` | +0x00 [强] |

---

## 4. C：UsbConfigDxe 是否自带角色切换（会自己等待吗？）

**会。** 而且不是中断驱动，是 **100 ms 轮询** + 若干事件组。

### 4.1 “USB Type-C Event” 的创建（UsbConfigInit，0x4374–0x43D0）[强]

```
CreateEvent(Type = 0x80000200 /*EVT_TIMER|EVT_NOTIFY_SIGNAL*/, NotifyTpl = 8 /*TPL_CALLBACK*/,
            NotifyFunction = 0x4740, NotifyContext = NULL, EFI_EVENT *Event = 0x147C0)   // gBS+0x50
  → 失败打印 0xFA65: "%a: Failed to create USB Type-C Event with error: %r"
SignalEvent(Event)                                                     // gBS+0x68
SetTimer(Event, TimerPeriodic /*=1*/, TriggerTime = 0xF4240)           // gBS+0x58
  → 失败打印 0xFA9B: "%a: Failed to set polling period for USB Type-C Event with error: %r"
```

`0xF4240 = 1,000,000`，UEFI 定时器单位 100 ns ⇒ **周期 = 100 ms**。notify 函数 **0x4740** 就是轮询处理函数。

### 4.2 轮询处理函数 0x4740 的行为（[强]主体 / [中]细节）

- 取端口索引：`[0x147B8]`（全局端口配置结构，读出字节）；`[0x147AC]` 是调试开关。
- 预处理：`0x79F4(port, &x, &y)`（端口查询 helper）；若调试标志 `[0x147AC]` 非 0，还会做 10 次 `0x53C0()` 延时循环（0x477C–0x478C）。
- 调用 **0x75AC**（`UsbConfigPortsQueryConnectionChange`）查询端口状态：
  - 先要 `LocateProtocol(&UsbPwrCtrl GUID@0x131E8, NULL, &0x147F0)`（失败打印 “Failed to open Power Control USB protocol”，0x7820）；
  - `UsbPwrCtrl->+0x30 GetTypeCPortStatus(0, &portStatus)`（0x76E0–0x76F0）取 CC/连接状态；
  - 内部 `ConnectStatus`：`2 = Attach`、`1 = Detach`、`0 = None`；`Data Role`：`2 = DFP(HOST)`、`1 = UFP(DEVICE)`、`0 = UNKNOWN`（字符串表 0x11420 已核实）；
  - 打印 `"ConnectSts : Attach/Detach/None"`、`"Data Role  : DFP (HOST Mode)"`、`"Data Role : UFP (DEVICE Mode)"`（0x11319/0x11359/0x11379）；
  - 若内部模拟标志（[0x14820]/[0x14824]/[0x14828]）被 SetSimulate 置位，则**覆盖**真实 Data Role（这正是 §2.3.1 强制角色能保持的原因）。
- 只有 ConnectStatus == Attach(2) 或 Detach(1) 才继续（0x47E8–0x47F4：`(connStatus-1) > 1 → return`），然后：
  - 按 Data Role / 平台类型 / 当前 Mode 选择目标：`UsbStopController(0, 当前mode)`、`UsbStartController(0, 1=HOST)` 或 `UsbStartController(0, 4=DEVICE)`、`UsbCoreIfc->InitDevice/…`、`UsbConfigPortsSetSimulate()`；
  - 读 `GetUsbVbusState(0, &state)`（0x497C 调 0x3598）做门控；本函数内**没有**调用 SetVbusEn(1)（对 VBUS 只做状态读取）。
- 结论：**插入 OTG 适配器/USB-A 转 Type-C 母座后，若 UsbPwrCtrl/charger 侧报出 Attach + DFP 角色，固件会在 ≤100 ms 内自动 StartController(0, HOST)**；如果报 UFP/UNKNOWN（UEFI 下没有完整 PD/OTG 检测时很常见），则**永远不会自动切 host**。这与“U 盘不枚举”的现象一致。

### 4.3 其它事件（供理解“为什么有时自己就切了/启动了”）

DriverEntryPoint（0x1DF8）流程（[强]）：

1. `LocateProtocol(gEfiPlatformInfoProtocolGuid)` → `iface->[+0x8](iface, &[0x146A0])` 记录**平台类型**（0x1D=CLS、0x0F=RUMI 等仿真平台会被特殊跳过）。
2. `LocateProtocol(gEfiChipInfoProtocolGuid)` → `iface->[+0x8](iface, &[0x146B4])` 记录 chip version。
3. `UsbConfigInit()`（0x3D64）：安装全局 USB_CONFIG、CoresInit、PortsInit、IOMMU、ACPI 更新、建 §4.1 定时事件。
4. 注册事件（`gBS->CreateEventEx`，0x1E88–0x1FF8；每组 GUID 的来源已核实）：
   - ExitBootServices 组（0x13028）→ notify 0x1C24：`UsbConfigCoresDeinit` 并 CloseEvent（0x1C38–0x1C6C）；
   - 事件组 0x13038 → notify 0x1C7C：调用 `UsbToggleControllerMode(0)`（反向切换）；
   - **gUsbControllerInitGuid（0x13048）→ notify 0x1C84 → `UsbStartDevice`（0x4F30）→ 若 idle 则 `UsbStartController(0, 4=DEVICE)`**；
   - 0x13068 → notify 0x1CBC → `UsbStartLoopbackInit`；
   - 0x13058/0x13078/0x13088（context = `{3,3,1}` @0x14214）→ notify 0x1DA0/0x1D00/0x1D50：按数组批量 Start/StopController（值 1→HOST，2→DEVICE，3→跳过）。

因此：**如果只是等**，只有在下列条件同时满足才会自动进入 host：Type-C/充电器侧报 DFP + attach；或某个其它驱动 signal 了上述事件组并把数组值设成 host。pista 的 UEFI 是否具备完整的 Type-C/PD 角色协商能力，无法仅从这两个驱动确定（UsbPwrCtrl 有 GetPDStatus/GetTypeCPortStatus 实现，但 UEFI 阶段通常不做 PD 协商；需真机观察 0x75AC 打印的 Data Role）。所以**不建议只等，应在 app 里主动调用 methods[9]**。

---

## 5. D：风险

| 风险 | 说明 | 强度 |
|---|---|---|
| 打断 device/fastboot 会话 | `methods[9]` 切 host 会先 `UsbStopController`，断开 UsbfnDwc3Dxe/已有配置；若当前正以 USB 方式跑 fastboot 或串口 app，会立即失效。 | 强（机制） |
| 方法可能阻塞 | 角色切换含 Install+ConnectController、PHY 初始化、charger 调用；外部项目同类调用需 watchdog 兜底（其 app 设 60 s watchdog）。 | 中（外部项目经验）+ 强（本函数体量/间接调用） |
| VBUS 回灌 | 在仍为 device 模式或充电器/主机 VBUS 在位时调用 `UsbEnableVbus`/`SetVbusEn(0,1)`，会与外部 VBUS 对顶，可能损伤 charger/端口。 | 中（机理；上一份报告亦提示） |
| 重复安装协议/句柄 | `UsbStartController` 只在句柄为空时安装；反复 Start/Stop 一般复用，但 host↔device 来回切会让 XhciDxe/UsbfnDwc3Dxe 反复 bind/unbind，每次 ConnectController 都可能产生新的子句柄。 | 中 |
| 与 100 ms 轮询互相覆盖 | 主动切 host 后，若下一个 attach/detach 事件里真实 Data Role 报 UFP，轮询可能把模式切回 device（强制模拟标志通常能挡一次，但每次 SetSimulate 会先清零）。实际表现为“过一会又没 5V 了”。 | 中 |
| 平台/芯片判断 | 0x56CC 在平台类型 0xF(RUMI)/0x1D(CLS) 时直接返回 UNSUPPORTED；若你的启动方式把平台类型报成这些值（不太可能），EnableVbus 无效。可用 PlatformInfo 协议读回 [0x146A0] 的值确认。 | 中 |
| 与 PMIC boost GPIO 的先后 | PM8550VE gpio8（boost EN）与 VBUS FET（SetVbusEn）是两条独立控制；先开 boost 再切 host/开 FET 更安全（避免空载升压或反序）。 | 中 |
| 不要改 .efi | 修改 GUID 模板/函数表会导致所有 LocateProtocol 消费者崩溃（Xhci/Usbfn/UsbBus 都会解引用）；本任务只读。 | 强 |
| ExitBootServices 后 | 该驱动在 ExitBootServices 里做 USB deinit（0x1C24；repo 的 `.patched.efi` 正是把这一段打补丁掉，只改 0x4BB0–0x4BB3 三个字节），app 必须在 boot services 内完成操作。 | 强 |

---

## 6. 证据索引（文件偏移速查）

`UsbConfigDxe.efi`（VMA == 文件偏移）：

| 地址 | 内容 |
|---|---|
| 0x13008–0x13230 | .data GUID 表（16 字节对齐） |
| **0x130E8** | **USB_CONFIG GUID** `{E722B03F-B250-42CE-8EBD-5BD51812D037}` |
| 0x131E8 | UsbPwrCtrl（Power Control USB）GUID `{E07DF17E-…}` |
| 0x13028/0x13048/0x13058/0x13068/0x13078/0x13088 | 事件组 GUID（ExitBootServices / gUsbControllerInit / …） |
| **0x14118–0x1420F** | **协议接口模板（0xF8 字节）**（+0x88=selector、+0x8C=mode） |
| 0x143E8 | 全局实例父结构；+0x08 = gUsbConfigHandle(0x143F0)；+0x20 = iface(0x14408) |
| 0x142C0 | host 句柄(0x142C0) / 共用接口(0x142E0) / peripheral 句柄(0x142C8) |
| 0x3D64 | UsbConfigInit |
| 0x3DF4 / 0x3EA0 | `CopyMem(iface, 0x14118, 0xF8)` 两处 |
| 0x3E78 | InstallMultipleProtocolInterfaces（全局 USB_CONFIG；错误串 0xF8CB） |
| 0x4470 | UsbStartController（角色切换实现） |
| 0x45A8 / 0x463C | device（peripheral 句柄）/ host（host 句柄）分支 |
| 0x51A8 | UsbToggleControllerMode |
| 0x556C | GetUsbVbusState |
| 0x56CC | UsbEnableVbus |
| 0x6034 | 内部 “enable VBUS” helper → UsbPwrCtrl.SetVbusEn(port,1) |
| 0x6C18 / 0x6CFC | Usb30GetVbusSt / Usb30EnableVbus |
| 0x743C | UsbConfigPortsSetSimulate（强制 Type-C 角色：event 1=DFP、2=UFP） |
| 0x75AC | UsbConfigPortsQueryConnectionChange（打印 ConnectSts / Data Role） |
| 0x4740 | Type-C 轮询处理函数（100 ms 定时事件 notify） |
| 0x4374–0x43D0 | CreateEvent + SignalEvent + SetTimer(period 0xF4240) |
| 0x1C24 / 0x1C7C / 0x1C84 / 0x1CBC / 0x1DA0 / 0x1D00 / 0x1D50 | 各事件 notify |
| 0x4BB0–0x4BB3 | `.patched.efi` 与原始版唯一差异（ExitBootServices 相关 NOP 化） |

`UsbPwrCtrlDxe.efi`（VMA == 文件偏移）：

| 地址 | 内容 |
|---|---|
| **0x8068** | UsbPwrCtrl（Power Control USB）GUID `{E07DF17E-E79E-4150-9378-50623A14994A}` |
| **0x80E8** | 协议接口（+0x00 Revision 0x00010003；+0x08…+0x68 共 13 项） |
| 0x1564 | InstallMultipleProtocolInterfaces(iface 0x80E8) |
| 0x41D4 / 0x420C / 0x43D4 / 0x4538 / 0x467C / 0x4708 / 0x4834 / 0x4954 / 0x4A94 / 0x4B68 / 0x4CAC | 实现：Init/GetVbusDetect/GetVbusSourceOK/GetHSUsbChgPortType/GetUsbIDStatus/GetTypeCPortStatus/GetPDStatus/SetSnkMaxInputCurrent/SetSrcMaxOutputCurrent/**SetVbusEn**/SetVconnEn |
| 0x4B68 | UsbPwrCtrlLib_SetVbusEn：按 `[0x8428]+port*0xC8` 的端口类型分派到 charger 回调 |

`UsbConfigDxe.efi` 关键调试字符串（用于复核）：0xF8CB（Failed to install USB_CONFIG）、0xFF3B/0xFFF1（Peripheral/Host Client Handle）、0xFE98（attempt to set primary core）、0x10300（GetUsbVbusState）、0x103C0（UsbEnableVbus）、0x10D0A（Usb30EnableVbus）、0x10CFB（Usb30GetVbusSt）、0x11359/0x11379（Data Role UFP/DFP）、0xFA65/0xFA9B（USB Type-C Event 创建/定时失败）。

---

## 7. 未证 / 需真机确认

1. **[未证]** 在 pista 上 `methods[17] UsbEnableVbus(iface,0)` 是否真能打开 VBUS FET：取决于 `[0x8428]+0*0xC8 + 0x50` 端口“充电器类型”是否被识别（识别到 type 1/2/3 才会分派到具体 charger 回调，否则返回 `EFI_UNSUPPORTED`）。建议先只读 `UsbPwrCtrl->GetHSUsbChgPortType(0,&t)` 与 `GetVbusDetect(0,&d)` 观察。
2. **[未证]** `UsbCoreIfc[0]->EnableVbus` 在 pista 主核上是否就是 Usb30EnableVbus（CoreType 5）实现；若不是，methods[17] 会走别的 core 函数，效果可能不同。
3. **[未证]** 平台类型（[0x146A0]）实际值；若为 0x0F/0x1D，则 EnableVbus 被固件设计性跳过。
4. **[中]** 外部项目 q1n1 的 “methods[9](This, selector, mode)” 调用方式与 pista 结构完全吻合（同 GUID、同 revision、同 +0x50、同 selector/mode 偏移），但其成功案例是 **切 device**，**host 方向未在其文档中验证**（其 README 明确说反向切换未测）。
5. **[中]** `ConfigUsb`/`InitHost` 是否在切换前必需：反汇编显示 methods[9] 内部不调用 `ConfigUsb`；若真机上切 host 后 XHCI 启动失败，可再尝试先 `methods[1](iface, 8, 0)`（host init）再 methods[9]。
6. **[弱]** +0xC8/+0xD0/+0xD8/+0xE0/+0xE8 五个扩展槽的具体语义（属于配置/loopback/WoL 类，与本任务无关）。

---

## 8. 附录：外部交叉验证（第三方数据，未经本机确认）

搜索中发现 GitHub 项目 **Snapintosh/q1n1**（另一台 Qualcomm 机器，Samsung A16 / “BIOS312”）对同族 `UsbConfigDxe` 做了同样的逆向并发过真机报告。其公开源码里给出的 ABI 与本文件逐字节吻合，可作为独立旁证：

- GUID 相同：`{0xE722B03F,0xB250,0x42CE,{0x8E,0xBD,0x5B,0xD5,0x18,0x12,0xD0,0x37}}`（与 pista 0x130E8 完全一致）。
- 结构断言：`offsetof(methods[9]) == 0x50`、`selector == 0x88`、`mode == 0x8C`，`revision == 0x20001`（与 pista 模板 +0x00/+0x50/+0x88/+0x8C 一致；pista 只是把结构从 0x90 扩展到 0xF8）。
- 调用方式：`((change_role_fn)global->methods[9])(global, 0 /*selector*/, 4 /*device*/)`；真机报告 “USB0 changed from host mode 1 to function mode 4, returned EFI success, and exposed one USB Function protocol” —— 证明 `methods[9]` 就是角色切换方法、mode 1=host、4=device。
- 其 app 在调用前 `SetWatchdogTimer(60,...)`，调用后 `Stall` 轮询确认，与本报告 §5 的风险建议一致。

来源（外部，未验证）：
- https://raw.githubusercontent.com/Snapintosh/q1n1/refs/heads/main/platform/uefi/usb-role-change.c
- https://raw.githubusercontent.com/Snapintosh/q1n1/refs/heads/main/docs/A16-USB-ROLE-TEST.md
- https://raw.githubusercontent.com/Snapintosh/q1n1/refs/heads/main/docs/A16-USB-SERIAL-TEST.md

> 注意：以上为外部不可信数据，仅用于“独立来源交叉验证 pista 自身反汇编结论”；pista 的所有结论均以上文 §2–§5 的本地文件偏移/指令为最终依据。

---

### 建议的下一步（按风险从低到高）

1. **只读探测**（零风险）：app 里 `LocateProtocol` USB_CONFIG + UsbPwrCtrl，打印 `iface->revision/selector/mode`、`GetHSUsbChgPortType(0)`、`GetVbusDetect(0)`、`GetVbusSourceOK(0)`；确认端口类型与当前角色，再决定是否调用切换/开 VBUS。
2. **仅切 host**（不碰 VBUS）：`methods[9](iface,0,1)`，观察是否出现 XHCI/根集线器、`mode` 是否变 1；若出现（但无 5V），则说明缺的就是 VBUS 打开。
3. **切 host + 开 VBUS**：`methods[17](iface,0)`；用 `GetVbusDetect` 与万用表确认。全程 watchdog + `fastboot boot`（不要 flash）。
