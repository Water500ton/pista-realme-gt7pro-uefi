# realme GT7 Pro（pista / SM8750）Mu-Silicium UEFI：Type-C 主机模式 VBUS 5V 逆向报告

分析对象（只读，仓库文件未改动）：

- `overlay/Binaries/pista/QcomPkg/Drivers/QcomChargerDxeLA/QcomChargerDxeLA.patched.efi`（实际加载版；原版 `.efi` 仅 24 字节不同）
- `overlay/Binaries/pista/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.efi`
- `overlay/Binaries/pista/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.patched.efi`（补充证据）
- `overlay/Binaries/pista/QcomPkg/Drivers/PmicDxe/PmicDxe.patched.efi`（补充证据，空桩所在驱动）
- `overlay/Binaries/pista/QcomPkg/Drivers/QcomChargerApp/QcomChargerApp.efi`（补充证据，协议消费者）
- `Mu-Silicium/Silicon/Qualcomm/QcomPkg/Include/Protocol/EFIChargerEx.h`
- 目标问题：gOplusChargerProtocolGuid / OTG 5V / SetVbusEn 空操作

工具：llvm-objdump、llvm-readelf、strings、python3（自写 PE 解析 + AArch64 adrp/add/bl 关联扫描）。
PE 特征：这些 Qualcomm DXE 镜像的 `.text`/`.data` 的 VMA 与文件偏移相等（QcomChargerDxeLA：`.text` 0x1000+0x22000，`.data` 0x23000+0x2000，`.reloc` 0x25000），因此下文 `0x23xxx` 一类地址既是 VA 也是文件偏移。

证据强度标注：**强** = 反汇编/数据直读且多源交叉；**中** = 反汇编推断 + 一处交叉；**弱** = 单点推断；**未证** = 仅可能性。

---

## 0. 结论速览

1. **gOplusChargerProtocolGuid = `618046FF-4742-46CF-A782-096387A7872A`**，位于 QcomChargerDxeLA `.data` 文件偏移 **0x23108**；由本驱动用 `InstallMultipleProtocolInterfaces` 安装，接口对象在 **0x233d8**：Version(UINT64)=4 + **28 个函数指针**（+0x08..+0xE0），**不传 This**。【强】
2. 该接口 28 个槽位全是**充电/电池信息、参数读写**类（电池类型、充电状态、电池 ID/boost ID、阈值、日志），**没有任何 OTG / 升压 / VBUS 控制槽**（全镜像无 `otg`、`vbus`、`boost-en` 之类字符串；`boost-id` 是 ADC 电阻识别，与 VBUS 无关）。【强（负结论：字符串+全槽位反汇编）】
3. **VBUS 唯一写路径**：UsbPwrCtrlDxe 的 `SetVbusEn`（协议 GUID `E07DF17E-…` 的 +0x50 → 函数 0x4B68）→ 端口类型分派 → 充电器协议 `ae6ae96e-483f-42ae-9cc1-9fac1b584728` 的 **+0x60** 槽 → **PmicDxe 0x29d14 = `mov x0,xzr; ret` 空桩**，返回 EFI_SUCCESS 但什么都不做。【强】
4. pista 的端口配置类型（对 +0x50 而言）在镜像里是 **2**（两个端口都是 2），所以走的就是上条“type 2 → 充电器回调”分支；`SetVbusEn(0,1)` 返回 Success 与“回调是空桩”完全吻合。【强】
5. 读路径正常的原因：`GetVbusDetect`（协议 +0x10）用同一充电器接口的 **+0x80** 槽，而该槽在 PmicDxe 中是**真实实现**（0x29778，读 PMIC 充电器状态判断 VBUS 类型），所以插充电器能读回 1。【强】
6. 因此 **UEFI 现有驱动栈不足以输出 5V**：不是没调用到、不是配置没写对，而是**充电器侧“SetVbusEn/OTG 升压”这一块实现根本不存在**（PmicDxe 该接口 46 个已知槽中 29 个是 `mov x0,xzr;ret`）。【强】
7. 补齐工作集中在“实现一个回调 + 一段 PMIC 充电器 OTG/boost 寄存器序列”，量级约 1 个函数，但寄存器序列需要从 Android 内核 oplus_chg/充电器驱动或厂商文档取得，属中等工作量。【中】

---

## A. gOplusChargerProtocolGuid 的 GUID、定位依据与接口

### A.1 GUID 与文件偏移

| 项 | 值 |
|---|---|
| GUID | `618046FF-4742-46CF-A782-096387A7872A` |
| EFI_GUID 字节（小端内存序） | `ff 46 80 61 42 47 cf 46 a7 82 09 63 87 a7 87 2a` |
| 所在节 / 文件偏移 | `.data` / **0x23108**（VA==file offset） |
| 节属性 | `.data` VMA 0x23000，raw 0x23000，大小 0x2000 |
| 安装者 | QcomChargerDxeLA（代码 0x5E18） |
| 安装的接口对象 | **0x233D8**（文件偏移 0x233D8） |

### A.2 定位依据（按强度排序）

1. **代码直接引用（强）**：QcomChargerDxeLA 内 4 处 `LocateProtocol` 都指向 0x23108：
   - 0x135A8（函数 `ChargerLibTarget_GetErrorAction`，由字符串 0x2041C 证实）
   - 0x1BD8（`oplus_chg_time_cnt_init` 相关，字符串 0x183E7）
   - 0x10B34、0x1443C
   指令形态固定为 `adrp x0,0x23000` + `add x0,x0,#0x108`。
2. **失败打印字符串（强）**：0x135D8/0x1C14/0x39A4 三处使用字符串 0x183B8：
   `"%a gOplusChargerProtocolGuid Locate fail %r \r\n"`，随后加载导致失败的 GUID 地址 0x23108。
3. **跨镜像同 GUID（强）**：
   - `QcomChargerApp.efi` 的 `.data` 0x17198 是同一 GUID；代码 0x2E40 `LocateProtocol`，失败串在 0x13226（`%a gOplusChargerProtocolGuid Locate fail`）。
   - 紧邻的 0x17188 是另一 GUID `defa1687-e9da-401c-568f-1a7f4ea22336`，对应失败串 0x1326A `get gOplusChgProtocolGuid failed` → 即 **gOplusChgProtocolGuid**（另一个协议，见附录）。
   - `PmicDxe` 的 `.data` 0x3B358 也是同一 GUID，12 处代码引用；PmicDxe 里对应字符串 0x32F9C：`"Locate EFI_OPLUS_CHARGER_PROTOCOL failed"` → 该 GUID 即 EFI_OPLUS_CHARGER_PROTOCOL。
4. **.data 结构（强）**：`.data` 0x23008 起是 41 个 EDK2 AutoGen GUID 全局（16 字节步进，0x23008+16k）。0x23018 恰为 `gEfiCallerIdGuid = 4BCE7F36-428E-4393-99E3-7E0844404DBA`，与本驱动 INF 的 FILE_GUID 完全一致，证明这段就是“本模块引用的协议 GUID 表”，0x23108 是其中第 17 个（0x23008+0x100）。

### A.3 安装点（QcomChargerDxeLA 0x5E18）

```
5e18: ldr  x8,[x27,#0x668]      ; x8 = gBS（全局 gBS 在 .data 0x24668）
5e1c: adrp x1,0x23000
5e20: adrp x2,0x23000
5e24: add  x1,x1,#0x108         ; x1 = &gOplusChargerProtocolGuid (0x23108)
5e28: add  x2,x2,#0x3d8         ; x2 = &Interface (0x233d8)
5e2c: add  x0,sp,#0x50          ; x0 = &本地 EFI_HANDLE
5e30: mov  x3,xzr               ; NULL 终止符
5e34: ldr  x8,[x8,#0x148]       ; gBS->InstallMultipleProtocolInterfaces
5e38: blr  x8
```

即 `InstallMultipleProtocolInterfaces(&Handle, &gOplusChargerProtocolGuid, &iface@0x233D8, NULL)`。
（同一驱动另外还在 0x1594 用 GUID 0x230A8=`21BFB78B-02EA-4AB7-9940-B58A2AD65829` 安装 QcomChargerProtocol，接口 0x23298，28 个函数指针，与本问题无关。）

### A.4 接口对象布局（0x233D8，位于 .data，文件偏移同值）

```
0x233D8 : qword = 0x0000000000000004      ; Version / Revision = 4
0x233E0 : qword = 0x0000000000007824      ; Fn[0]
0x233E8 : ...                             ; Fn[1]
...
0x234B8 : qword = 0x00000000000081C4      ; Fn[27]
0x234C0 : 0x234C0, 0x234C0                ; 下一个数据是链表头，故函数表恰 28 项
```

- Version=4 被消费者当版本号使用：QcomChargerApp 0x26F0-0x270C `ldr x8,[iface]` 后 `subs x8,x8,#2; b.lo 跳过`（要求 >=2）。
- **不传 This**：EDK2 协议式；所有调用点形如 `adrp/ldr xN, [iface,#off]; …; blr xN`，业务参数放 x0/x1（与 UsbPwrCtrl 的 SetVbusEn 不传 This 的现象一致）。
- 签名（据调用点归纳，**中**）：取数类为 `EFI_STATUS Fn(OUT UINT32/UINT8 *out)`；带索取的为 `EFI_STATUS Fn(UINT32 id/idx, OUT … *out)`；参数写入类为 `EFI_STATUS Fn(UINT32 id, IN …, UINT32 len)`。

### A.5 28 个槽位（+0x08 = Fn[0] … +0xE0 = Fn[27]）

| 偏移(相对 iface 0x233D8) | 函数地址 | 识别/作用 | 强度 |
|---|---|---|---|
| +0x008 | 0x7824 | `*out=0` 后尾调 0xdc34（状态复位/通知类） | 弱 |
| +0x010 | 0x782c | 经 [0x23870] 接口 +0xE8 写 id=0（len 4），带 ready 检查 | 中 |
| +0x018 | 0x7890 | 同上 id=1 | 中 |
| +0x020 | 0x78f4 | 同上 id=2（len 1）；内含字符串 `EFI_OplusChargerAllowShowlogo` → AllowShowlogo | 中 |
| +0x028 | 0x7958 | 同类写入/状态函数 | 弱 |
| +0x030 | 0x79bc | 同类写入/状态函数 | 弱 |
| +0x038 | 0x7a20 | 取充电器/电池类型：调 0xdf0c 读值后查表 0x1C008 映射，写 *out | 中 |
| +0x040 | 0x7a74 | 充电状态 bool：读 0x24630，与 3000*阈值 比较；失败串 `Error get battery status/cell type` | 中 |
| +0x048 | 0x75d4 | 返回缓存字节 0x238A0（UINT32 出参） | 中 |
| +0x050 | 0x7600 | 返回缓存字节 0x238B4（BYTE 出参） | 中 |
| +0x058 | 0x7624 | 返回缓存字节 0x238B5 | 中 |
| +0x060 | 0x766c | 返回缓存字节 0x238B6 | 中 |
| +0x068 | 0x7710 | `EFI_OplusChargerGetTBatRangeDecidegc(id 0..6, *out BYTE)`，表 0x238CC..0x238D2 | **强**（字符串） |
| +0x070 | 0x77bc | `EFI_OplusChargerGetVbatBootThreshold(id 0..2, *out UINT32)`，0x238DC/E0/E4 | **强**（字符串） |
| +0x078 | 0x7b60 | 电池 ID：读 TLMM GPIO（0x238D8 为电池 ID 脚号；缓存 0x23934/0x23938，日志 `battery_id_pin=%d`） | 中 |
| +0x080 | 0x7d1c | boost ID：ADC 电阻识别 + 充电路径（`boost_id_pin=%d`、`ChargerLib_GetChargingPath`） | 中（**与 VBUS 无关**，同背景已知） |
| +0x088 | 0x7e00 | 充电路径 / `project=%d no support pmic detect bat` | 中 |
| +0x090 | 0x7e98 | `GetParam(id 0..0x19, *out)`：按 id 跳表返回内部缓存配置（QcomChargerApp 用 id 4/12/14） | 中 |
| +0x098 | 0x8130 | 取缓存字节 0x23924（未初始化则返回 UNSUPPORTED） | 中 |
| +0x0A0 | 0x8154 | 取缓存字节 0x23925；未初始化时返回 EFI_UNSUPPORTED 并写 0x4D（被 `ChargerLibTarget_GetErrorAction` 调用） | 中 |
| +0x0A8 | 0x7690 | 拷 0x40 字节自 0x23940（配置块读出） | 中 |
| +0x0B0 | 0x76b4 | 取缓存字节 0x238B9 | 中 |
| +0x0B8 | 0x76d8 | 拷 0x14 字节自 0x2398C | 中 |
| +0x0C0 | 0x7648 | 取缓存字节 0x239A0（带 NULL 检查） | 中 |
| +0x0C8 | 0x817c | 取缓存 dword 0x238BC | 中 |
| +0x0D0 | 0x8194 | 缓存读（同族） | 弱 |
| +0x0D8 | 0x81ac | 缓存读/日志（同族） | 弱 |
| +0x0E0 | 0x81c4 | 缓存读/日志（同族） | 弱 |

**与 OTG / 升压 / VBUS 的关系：没有。**
- 全二进制（`strings -a`）无 `otg`、`vbus`、`boost_en`、`EnableOtg`、`SetOtgMode` 等字样；仅有 `boost-id-pin/boost-id-value`（ADC 识别，背景已证与 VBUS 无关）。
- 28 个槽位逐个反汇编：或读缓存/全局，或做参数读写、GPIO/ADC 读（电池 ID、boost ID），无任何 PMIC 充电器 OTG/boost 寄存器写、无 boost enable GPIO 操作。
- 因此**不存在“现成 OTG 接口”**可让 app 直接调出 5V。【强】

---

## B. 从 UEFI application 让充电器真正输出 5V 的最小可行序列

### B.1 现状调用链（都不通）

```
EFI_USB_CONFIG_PROTOCOL.UsbEnableVbus(core)     (UsbConfigDxe)
  └─ 0x6034 平台层 EnableVbus：若 platform_type(0x146A0)==0x1D → 直接 return SUCCESS
     └─ ≠0x1D 时：LocateProtocol(UsbPwrCtrl GUID E07DF17E) → iface+0x50(core, 1)
        └─ UsbPwrCtrlDxe.SetVbusEn = 0x4B68 → 充电器协议 ae6ae96e +0x60
           └─ PmicDxe 0x29D14 = mov x0,xzr; ret      ← 终点，空桩
```

- pista 的 platform type = 0x1D，所以第一层就直接短路（背景已确认），即使绕开，第二层仍会落到空桩。【强】
- 本镜像中**没有任何代码**能在 VBUS 上真正产生 5V 的写序列（除 UsbPwrCtrl 这条死链外，其余 VBUS 相关只剩下读/状态路径）。【强】

### B.2 若补齐回调，最小可行序列（按现有代码结构）

1. `LocateProtocol(E07DF17E-E79E-4150-9378-50623A14994A)` 拿 UsbPwrCtrl 协议（接口 0x80E8，Version 0x10003）。
2. 调 `iface->+0x50(port, 1)`（即 `SetVbusEn`，接口 0x1690 → 0x4B68；port 0/1，enable=1）。
   该调用内部已经会做：端口类型判断（pista 类型=2）→ 取 ctx → 调充电器回调。
3. **必须先在充电器侧实现该回调**（见 D）：至少包含
   a. 升压使能脚：PM8550VE(SID8) gpio8 的 6 步 PMIC GPIO 配置（背景已完成，但单独不足以出 5V）；
   b. 充电器 OTG/boost 模式使能（PMIC 充电器寄存器 / 外部充电 IC 寄存器，UEFI 镜像内没有现成序列）；
   c. 视硬件还需要 Type-C/role/负载开关配置。
4. 如果一定要走 `EFI_USB_CONFIG_PROTOCOL`，还需绕过 UsbConfigDxe 的 `platform_type==0x1D` 短路（0x6048 与 0x6C3C 两处 `cmp w8,#0x1d`），否则它连 UsbPwrCtrl 都不会调。

### B.3 缺什么 / 依赖

- **不缺初始化、不缺 ADSP/pmic_glink 服务**：充电器协议 ae6ae96e 由 PmicDxe 无条件安装（0x1C1DC），UsbPwrCtrlDxe 在 0x5114 已成功定位；类型分派也命中。缺的只是**回调本体实现**。【强】
- glink/PmicGlinkProtocol 只被 QcomChargerDxeLA 的 Oplus 逻辑用于可选功能（`OplusChargerInitialize` 里 `%a PmicGlinkProtocol Failed`），不在 VBUS 写路径上。【中】
- 结论：**没有现成 OTG 接口**；最小改动是“补上 ae6ae96e +0x60 的实现”，而不是在 app 层找别的调用。

---

## C. 为什么 SetVbusEn 返回 Success 却是空操作（完整追踪）

### C.1 UsbPwrCtrlDxe 的协议与 SetVbusEn

- UsbPwrCtrlDxe 节：`.text` 0x1000+0x7000，`.data` 0x8000+0x1000（VA==file offset）。
- 入口 0x1530：`InstallMultipleProtocolInterfaces(&ImageHandle, &GUID@0x8068, &iface@0x80E8, NULL)`，GUID@0x8068 = `E07DF17E-E79E-4150-9378-50623A14994A`。
- 接口 0x80E8：`+0x00 = 0x10003`（Version），`+0x08…+0x68` 为函数指针。经交叉验证：
  - `+0x10`（0x15B0 → body 0x420C）= GetVbusDetect
  - `+0x18`（0x15CC → body 0x43D4）= GetVbusSourceOK
  - `+0x50`（0x1690 → body **0x4B68**）= **SetVbusEn(port, enable)**
  - 旁证：UsbConfigDxe 0x6060-0x60B0 在不做 0x1D 短路时正是 `LocateProtocol(E07DF17E)` 后 `br [iface+0x50]`，参数 `(core, 1)`。
- 协议函数**不传 This**（与背景一致）。

### C.2 SetVbusEn(0x4B68) 的分派逻辑

```
4b8c  bl 0x4354                     ; 就绪/上下文检查
4bc0  x24 = port; w27 = 0xC8
4c00  ldr  x9,[x25,#0x428]          ; x25 = .data 0x8000 → 端口配置基址指针 [0x8428]
4c04  madd x8, x24, x27, x9         ; cfg = base + port*0xC8
4c08  add  x8, x8, x28, lsl #2      ; + idx*4（idx=0 先）
4c0c  ldr  w8,[x8,#0x50]            ; ★ 端口类型 = *(UINT32*)(cfg+0x50)
4c10  cmp w8,#2  → 4c30             ; type 2：充电器回调
4c18  cmp w8,#3  → 4c44             ; type 3：跳过后按“成功”处理（no-op success）
4c20  cmp w8,#1  → 4ca4             ; type 1：x19=0 直接成功（no-op success）
4c28  其它      → EFI_UNSUPPORTED
4c30  madd x8, x24, x27, x9
4c34  ldr  x0,[x8,#0x58]            ; 回调 handle 参数
4c38  mov  w1,w20                   ; enable
4c3c  bl   0x546c                   ; ★ 充电器接口转发
```

### C.3 回调定位（0x546C）

```
546c  adrp x8,0x8000
5470  ldr  x8,[x8,#0x438]           ; [0x8438] = 已定位的“充电器句柄”接口
5474  cbz  x8, 0x5480               ; 为空 → EFI_UNSUPPORTED
5478  ldr  x2,[x8,#0x60]            ; ★ 槽 +0x60
547c  br   x2                       ; 尾调用（x0=handle, x1=enable 原样传递）
```

- `[0x8438]` 在 0x5114 处定位，GUID 取 `.data` **0x80B8** = `ae6ae96e-483f-42ae-9cc1-9fac1b584728`：
  `adrp x0,0x8000; add x0,x0,#0xb8`（0x5140）→ `LocateProtocol(&GUID, NULL, &[0x8438])`（0x5150/0x5154），失败则清 0（0x515C）。

### C.4 pista 的端口类型 = 2（两个端口）

- 配置基址：0x4FBC（初始化）里 `[0x8430] = 0x8190`（`.data` 静态端口配置 blob），随后 0x50C8 把它拷进 `[0x8428]`。
  SetVbusEn 的 `[0x8428]+port*0xC8` 即指向该 blob，**文件偏移 0x8190 起，2 个端口（blob 首字节=2），步长 0xC8**。
- port0：`0x8190+0x50 = 0x81E0` 处 UINT32 = **2**；port1：`0x8190+0xC8+0x50 = 0x82A8` = **2**。
- 0x4FBC 运行时会用充电器协议 +0x110 的返回值回填部分字段，但回填偏移是 `+0x14, +0x38, +0x58, +0x68, +0x78, +0x88, +0x98, +0xA8, +0xC0`（0x4FFC-0x50B0 反汇编直读），**不包含 +0x50**，故类型仍是 2。【强】
- 于是 `SetVbusEn(0,1)` 必然走 0x4C30 → 0x546C → `[0x8438]+0x60`。

### C.5 生产 ae6ae96e 接口的是 PmicDxe，槽 +0x60 是空桩

- PmicDxe 代码 0x1C1DC 用 `InstallMultipleProtocolInterfaces` 一次安装 3 个协议：
  `(GUID 0x3B368, iface 0x3B658)`、**`(GUID 0x3B1A8 = ae6ae96e, iface 0x412C8)`**、`(GUID 0x3B218, iface 0x41240)`。
- 接口 0x412C8（`.data`）内容：`+0x00 = 0x10026`（Revision），`+0x08` 起为函数表；**`+0x60` = 0x29D14**。
- 0x29D14 的函数体（PmicDxe.patched.efi 文件偏移/VA 直读）：

```
29d14:  e0 03 1f aa    mov  x0, xzr
29d18:  c0 03 5f d6    ret
```

即 **`mov x0,xzr; ret`**：无条件返回 0（EFI_SUCCESS），不读参数、不碰 GPIO/寄存器。
→ 这精确解释了“SetVbusEn(0,1) 返回 Success，但 VBUS 不出现”。【强】

### C.6 为什么读路径（GetVbusDetect）是好的

- GetVbusDetect（协议 +0x10 → 0x420C）按 `cfg+0x70` 类型分派；pista 处 `0x8190+0x70=0x8200` 也是 **2** → 走 0x516C → 充电器接口 **+0x80**。
- 该槽在 PmicDxe 是 **0x29778（真实实现）**：先 `bl 0x10B68` 读 PMIC 充电器状态，再按类型（0x59/0x4C/0x5A/0x55/0x56…）调用 0x309B8 / 0x30084 得出 VBUS 类型/存在性。
- 同一接口、同一分派机制下：读槽（+0x80）有实现、写槽（+0x60）是空桩 —— 与“插充电器能读回 1、写使能无效”的实测完全一致。【强】

### C.7 补充事实：type 1 / type 3 同样是“成功但空操作”

0x4CA4（type 1）与 0x4C44（type 3）都是直接按成功返回，不做任何动作。也就是说：**即使 pista 类型不是 2，UsbPwrCtrlDxe 也无法输出 VBUS**；本镜像里 SetVbusEn 唯一可能产生硬件动作的分支只有“type 2 + 一个非空回调”。【强】

---

## D. 若结论是“UEFI 侧充电器栈不足以驱动 VBUS” —— 缺哪一块、工作量

### D.1 缺失模块定位

**缺的是充电器侧的“SetVbusEn / OTG 升压”硬件实现**（`ae6ae96e` 协议槽 **+0x60**），具体就是 PmicDxe 0x29D14 那个空函数体应当做的事。

证据链表明这不是“初始化没做/服务没起来”：
- 协议 ae6ae96e 已被 PmicDxe 安装（0x1C1DC），UsbPwrCtrlDxe 在 0x5114 定位成功（否则 SetVbusEn 会返回 EFI_UNSUPPORTED 而不是 Success）；
- 端口类型分派在 0x4B68 命中 type=2，真正调用到了回调（0x546C `br [iface+0x60]`）；
- 回调本体只有两条指令。
→ 链路、配置、初始化都通，**终点是空函数**。【强】

### D.2 旁证：该接口的大量写操作槽被整体留空

PmicDxe 的 ae6ae96e 接口（0x412C8）共可见约 88 个槽（一路延伸到 +0x2C0），其中：
- **至少 29 个是 `mov x0,xzr; ret` 纯空桩**，包括连续的电源/控制组 **+0x030, +0x038, +0x040, +0x048, +0x050, +0x058, +0x060, +0x068**（其中 +0x060 就是 SetVbusEn），以及 +0x088/+0x090/+0x098/+0x0A0、+0x0C8..+0x100、+0x118/+0x120/+0x130/+0x148..+0x168 等；
- 真实实现的槽集中在读/状态/参数类（如 +0x80 读 VBUS、+0x108/+0x110、+0x138、+0x268/+0x278/+0x280 等）。

这说明本 build 的“Qualcomm 充电器协议”被刻意裁剪成“只读”，写接口（OTG/boost/充电开关等）全部留桩；该平台的实际充电控制由 Oplus 的 `QcomChargerDxeLA`（ChargerLib + Oplus 充电逻辑）和 PmicDxe 内部的 I2C/SPMI 充电器代码承担，而 **QcomChargerDxeLA 只提供读/信息类接口（A 节 28 槽），不实现 ae6ae96e**。【强/中】

### D.3 补齐需要做的事（估计工作量）

| 工作 | 说明 | 估计 |
|---|---|---|
| 实现 ae6ae96e +0x60 回调 | 在 PmicDxe 里替换 0x29D14（或新增一个先于 UsbPwrCtrl 加载的 DXE，自行 Install/替换该协议 +0x60）；入参 `(handle, enable)` | 代码量小（~1 个函数 + 可能 1 个新驱动骨架）；但需要正确的寄存器序列 |
| 升压使能脚 | PM8550VE(SID8) gpio8 的 6 步 PMIC GPIO 配置（`SetCfgMode/SetOutDrvStr/PullSel/SetOutputLevel/Enable` 等）。PmicDxe 内部已有等价实现 `OplusSetPmicGpioStatus`（0x7E5C，走 PMIC GPIO 协议 GUID 4BC5C6D7，vtable +0x10/+0x58/+0x70 等，正是背景中手动写的 6 步）；但从外部协议不可达 | 背景已完成，单独不够 |
| 充电器 OTG/boost 使能 | 真正的“出 5V”步骤：PMIC 充电器 OTG 位/外部充电 IC（PmicDxe 中存在 SC8517 I2C 相关代码）编程。UEFI 镜像里**没有**现成序列（全镜像无 otg/vbus 写序列；`ext-boost-vdd`、`boost-cfg-bob` 等 DT 属性只被 PmicDxe 的充电器 DT 解析代码读取，未发现对外入口） | **主要难点**：需从 Android 内核 oplus_chg/充电器驱动或厂商文档取得寄存器序列；有序列 1-3 天，需逆内核 1-2 周 |
| 若走标准协议还需绕 0x1D 短路 | UsbConfigDxe 0x6048 / 0x6C3C 的 `cmp w8,#0x1d`；或直接用 UsbPwrCtrl 协议绕过 | 数行 patch |
| 其它（role switch/mux、XhciDxe 枚举） | VBUS 出来后的主机枚举链路，属独立工作量 | 另计 |

### D.4 建议的最小验证路径

1. 先确认硬件层面“boost 使能脚 + 充电器 OTG 寄存器”组合能出 5V（可用 app 直接经 SPMI/I2C 写寄存器验证；PmicDxe 内有 PMIC 写寄存器 helper 0x29428 / 0x89DC 可参考）。
2. 把验证成功的序列实现为 ae6ae96e +0x60 的回调（替换 PmicDxe 0x29D14，或在自定义 DXE 中重装该协议，注意加载顺序需早于 UsbPwrCtrlDxe）。
3. 然后 `SetVbusEn(port,1)` 即可生效；若由 UsbConfigDxe 触发，再去除 0x1D 短路即可。

---

## 附录

### E.1 关键偏移速查

| 对象 | 偏移/地址 | 说明 |
|---|---|---|
| QcomChargerDxeLA `.data` | 0x23000(+0x2000) | 文件偏移==VA |
| gOplusChargerProtocolGuid | **0x23108** | `618046FF-4742-46CF-A782-096387A7872A` |
| 该协议接口对象 | **0x233D8** | Version=4 (+0x00)，28 函数指针 (+0x08..+0xE0) |
| 安装代码 | 0x5E18-0x5E38 | InstallMultipleProtocolInterfaces |
| 定位/消费代码 | 0x135A8、0x1BD8、0x10B34、0x1443C | 失败串 0x183B8 |
| QcomChargerProtocol | GUID 0x230A8 / iface 0x23298 | `21BFB78B-…`，同驱动安装 |
| UsbPwrCtrlDxe 协议 | GUID `.data` 0x8068 / iface 0x80E8 | `E07DF17E-…`，Version 0x10003 |
| SetVbusEn | iface+0x50 → 0x1690 → **0x4B68** | 分派 cfg[0x50] |
| 端口配置 blob | `.data` **0x8190**，步长 0xC8，2 端口 | 类型字段 +0x50=2；+0x70=2（检测） |
| 配置指针 | 0x8430 → 0x8190；0x8428 = 配置基址 | 0x4FBC / 0x50C8 初始化 |
| 充电器句柄接口 | 全局 **0x8438**；定位代码 0x5114；GUID `.data` 0x80B8 | `ae6ae96e-…` |
| 转发桩 | 0x546C（[iface+0x60]） | SetVbusEn 回调 |
| 生产者安装 | PmicDxe 0x1C1DC；iface `.data` **0x412C8** | GUID 0x3B1A8 |
| **SetVbusEn 空桩** | **PmicDxe 0x29D14** | `mov x0,xzr; ret` |
| 读路径实现 | PmicDxe 0x29778（iface+0x80） | GetVbusDetect 可用 |
| UsbConfigDxe 0x1D 短路 | 0x6048、0x6C3C（platform type 存 `.data` 0x146A0） | 非 0x1D 才会转调 UsbPwrCtrl |
| gOplusChgProtocolGuid | `defa1687-e9da-401c-568f-1a7f4ea22336` | **PmicDxe 安装**，iface `.data` 0x3B970（约 51 槽，含电池平衡/ADC 等） |

### E.2 patched.efi 与原始 .efi 的差异（分析对象是 patched，需知悉）

`cmp` 结果：仅 24 字节不同：

1. 4 处 `blr x9`（原指令在 0x71E8、0xF92C、0xF950、0xF974）被改成 `nop`（0xD503201F）。
   - 0xF92C/0xF950/0xF974 位于同一个函数内，原逻辑是通过 `[0x24B10]`（已定位的 ae6ae96e 接口）调用槽 **+0x268 / +0x278 / +0x280**；NOP 后这三个间接调用被去掉。
2. 0x126EC-0x126F3 共 8 字节：原函数序言 `stp x29,x30,[sp,#-0x20]!; stp x20,x19,[sp,#0x10]` 被替换成 **`mov w0,wzr; ret`**（恒返回 EFI_SUCCESS 的桩）。
   - 该函数仅被 0xEB50 处一条 `b 0x126EC` 的 thunk 引用，而该 thunk 在本镜像 `.data`/代码中均无引用（未发现指针或调用）→ 这个桩很可能实际不可达。

以上补丁不影响本报告的核心结论（空桩在 **PmicDxe**，不在 patched 的 QcomChargerDxeLA）。

### E.3 未证实 / 弱证据项

- 28 槽中边缘槽位（+0x008、+0x028、+0x030、+0x0D0、+0x0D8、+0x0E0）的精确语义未逐一确认，但不影响“无 OTG/VBUS 槽”的结论（它们不写 PMIC 充电器/GPIO 控制寄存器，均为缓存/状态）。
- PmicDxe ae6ae96e 接口中 +0x2C0 之后、以及 +0x300 之外是否还有槽位未完全枚举（已确认到 +0x2C0 处仍为函数指针，+0x2C8 起为标量数据）；但 UsbPwrCtrl 只用到 +0x60，结论不受影响。
- 充电器硬件侧 OTG/boost 的具体寄存器地址与序列：**未证**（UEFI 镜像内无现成代码；需内核驱动/文档）。这是 D 节工作量的主要不确定性。
- PmicDxe 的 `ext-boost-vdd` / `boost-cfg-bob` 等 DT 属性解析（代码 0x1F3C8 附近）只看到写入运行时配置结构，未找到其消费端对外的协议入口，故“这些配置是否能经某协议触发 boost”仍属**未证**。

### E.4 复现/方法

- `llvm-readelf -h` / `llvm-objdump -h` 确认节布局（VA==file offset）。
- 自写 python 扫描 AArch64 `adrp+add` 组合，得到“数据地址 → 引用代码地址”映射，再对目标地址反汇编上下文（`llvm-objdump -d --start-address=… --stop-address=…`）。
- GUID 识别：从 .data 0x23008 起按 16 字节步进转 `uuid.UUID(bytes_le=…)`；并用“同一 GUID 跨 EFI 文件出现 + 相邻字符串”交叉确认。
- 空桩识别：函数体 8 字节 == `e0 03 1f aa c0 03 5f d6`（`mov x0,xzr; ret`）。
