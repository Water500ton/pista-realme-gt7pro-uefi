# 05 · UEFI SPMI、PMIC GPIO 与 GLINK 协议 ABI

> 日期：2026-11-30。对象：pista 工程随附的 Qualcomm UEFI PE 二进制及本机 Mu-Silicium 头文件。
> 本轮仅做离线分析；未操作手机、未执行 SPMI/GLINK 硬件事务、未修改驱动二进制。本文不是新的真机验证记录。
> 原厂供电选择、USB/OEM 属性命名空间及 ADSP 消息格式以 [04 · 原厂 OTG 路径与 GLINK 契约](04-原厂OTG路径与GLINK契约.md) 为准。本文恢复其下方可复用的 UEFI 传输 ABI。

## 1. 结论与证据边界

- **[事实]** `GlinkDxe` 提供通用通道 open/Tx/Rx-intent/RxDone/poll 接口，可供独立常驻客户端使用；方法不传 `This`。`PmicGlinkDxe` 是已有消费者，能用于交叉核对配置、回调与调用约定。
- **[事实]** `SPMI` 协议传 `This`，而且返回 32 位 SPMI 状态码，不是 `EFI_STATUS`。Bus、SID、16 位 PMIC 地址分开传递。
- **[事实]** 旧报告把 PMIC GPIO `+0x18` 标为 `SetConfig` 是错误的：该槽是只读输入状态 getter，只向一个 `UINT32` 输出。当前 14 槽接口未发现批量 SetConfig。
- **[事实]** GPIO GetConfig 没有返回输出锁存电平 `DIG_OUT_CTL(0x44).bit7`。保存该 buffer 不能完整恢复 GPIO 的所有原始寄存器状态。
- **[事实]** charger 协议 `+0x60` 是空桩，只能证明该 UEFI API 没有硬件动作。**不能由此推出 pista 一定还需要额外 OTG_EN、未知 FET 或 AP GPIO 序列。** 本机 `otg_boost_src=0` 的原厂路径是 ADSP GLINK，见报告 04。
- **[未知]** 加载 UEFI GlinkDxe 是否足以使 `lpass/charger_pd` 在本机启动阶段可用，以及远端是否接受所选属性，仍需实际连接、匹配回包和硬件读数验证。ABI 正确不等于远端服务已经存在。

标记：**事实**为本地字节、反汇编或明确头文件定义；**推断**为语义命名/工程解释；**未知**表示本轮没有证明。未公开或未找到的专用头文件不冒充已有定义。

## 2. 分析对象及复现

使用 `llvm-objdump -h/-d --triple=aarch64 --no-show-raw-insn`、Python `struct/uuid/hashlib` 分析。相关 PE 的 `.text/.data` 文件偏移与 VMA 相等，以下数值可同时作为文件偏移和反汇编地址；运行时调用必须通过已安装协议取得重定位后的指针，不能把文件 RVA 当函数绝对地址。

| 对象 | 大小 | SHA-256 |
|---|---:|---|
| [GlinkDxe.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/GlinkDxe/GlinkDxe.efi) | 61,440 | `2fd0530e45b28b1185713acc800aa7fe606d0ee0bd7bf05bf16f7756b6268b16` |
| [PmicGlinkDxe.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.efi) | 53,248 | `277fca2e650f7a57aa912cfde4f0bac74f6a6ea63a5f258404b930405f18007f` |
| [PmicDxe.patched.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/PmicDxe/PmicDxe.patched.efi) | 290,816 | `8e764ba00c67ae8d6639620580dfb949bb65ef295e37766a017cecda43656363` |
| [SPMI.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/SPMI/SPMI.efi) | 45,056 | `c0ce2f394bd8ff58bd0492889d99f937f9b65679b02630fc44cb4bd2a9ca25bb` |
| [SPMI.patched.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/SPMI/SPMI.patched.efi) | 45,056 | `ed71be6cd656c9dd166db43b618432bd2021550e3232d1ebf0334ecdac4e5d1f` |
| [UsbPwrCtrlDxe.efi](../../overlay/Binaries/pista/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.efi) | 40,960 | `1c9b5a92570db69d080795e78340f823bbebc3872aa1f74fc89fad759ab982f0` |

示例只读复现：

```bash
llvm-objdump -h overlay/Binaries/pista/QcomPkg/Drivers/GlinkDxe/GlinkDxe.efi
llvm-objdump -d --triple=aarch64 --no-show-raw-insn \
  --start-address=0x243c --stop-address=0x25c8 \
  overlay/Binaries/pista/QcomPkg/Drivers/GlinkDxe/GlinkDxe.efi
```

## 3. 通用 GLINK UEFI 协议

### 3.1 GUID、revision、安装点与状态码

**[事实]** GUID `3BFCF64D-00CD-41CB-BEA5-A76C3A243DED`，原始字节在 GlinkDxe `0xD068`；接口对象在 `0xD0C8`，首项为 `UINT64 Revision=0x10001`，表长 `0x90`。`0x1558–0x1580` 把 GUID `0xD068` 与接口 `0xD0C8` 传给 `InstallMultipleProtocolInterfaces`。

PmicGlinkDxe `0x2110–0x216C` 定位同一 GUID：`0x2144 add x0,...,#0x78` 指向该镜像 GUID `0xB078`，接口保存到 `0xB260`。

**下表所列已恢复方法不传 This。** 包装器既返回 `EFI_STATUS`，又通过最后的 `INT32 *` 写底层 GLINK 状态。例如 `0x1594–0x15C8`：

```asm
1594 ...                    ; 第三个参数 x2 = INT32 *Status
15a0 mov  x19, x2
15a4 bl   0x2c14
15a8 mov  w8, w0
15ac mov  x9, #0x21
15b0 movk x9, #0x8000, lsl #48
15b4 cmp  w0, #0
15b8 csel x0, xzr, x9, eq
15bc str  w8, [x19]
```

底层 0 成功，非 0 时包装器返回 `0x8000000000000021`（`EFI_COMPROMISED_DATA`），同时保留有符号底层错误。调用者必须同时检查两者；包装器不检查最后输出指针是否为 NULL。

### 3.2 vtable 与可复用签名

以下省略 `EFIAPI`，`Status` 均为 `INT32 *`；表中函数返回值均为 `EFI_STATUS`。

| 槽位 | 包装器 → 库实现 | 参数 |
|---|---|---|
| `+08` | `1594 → 2C14` | `RegisterLink(LINK_CFG *Cfg, const void *Priv, Status)` |
| `+10` | `15CC → 2D18` | `UnregisterLink(void *RegistrationHandle, Status)` |
| `+18` | `1604 → 243C` | `Open(const OPEN_CFG *Cfg, void **Channel, Status)` |
| `+20` | `163C → 25C8` | `Close(void *Channel, Status)` |
| `+28` | `1674 → 26A8` | `Tx(Channel, const void *PktPriv, const void *Data, UINTN Size, UINT32 Options, Status)` |
| `+30` | `16AC → 26C0` | vector Tx；最小实现不需要 |
| `+38` | `16E4 → 27C4` | `QueueRxIntent(Channel, const void *PktPriv, UINTN Size, Status)` |
| `+40` | `171C → 2978` | `RxDone(Channel, const void *Data, BOOLEAN Reuse, Status)` |
| `+48` | `1754 → 2AE4` | 本地 signals setter，本文最小实现不使用 |
| `+50` | `178C → 2B5C` | 本地 signals getter |
| `+58` | `17C4 → 2BB8` | 远端 signals getter |
| `+60` | `17FC → 2E00` | 与 `+80` 相同的通道 poll |
| `+68` | `1834 → 2F24` | 未充分命名，不应猜参数调用 |
| `+70` | `18F4` | 最小实现不使用 |
| `+78` | `186C → 2E8C` | `PollLink(RegistrationHandle, UINT32 *Pending, Status)` |
| `+80` | `18A4 → 2E00` | `PollChannel(Channel, Status)` |
| `+88` | `18DC` | 最小实现不使用 |

### 3.3 Link registration 配置：0x28 字节

```c
typedef struct {
  UINT32 Version;       // +00，必须为 1
  UINT32 Reserved;      // +04
  const char *Transport;// +08，"SMEM"
  const char *Remote;   // +10，"lpass"
  void (*Notify)(const LINK_INFO *Info, void *Priv); // +18
  void *Handle;         // +20，RegisterLink 写入的输出句柄
} LINK_CFG;
```

**[事实] RegisterLink 的第二参数是回调 Priv，不是输出句柄地址。** 库函数 `0x2C28–0x2C38` 检查 version/callback；`0x2D00–0x2D08` 保存 callback、第二参数 priv，并执行 `str x21,[x19,#0x20]`，直接写 `Cfg.Handle`。

`UnregisterLink` 和 `PollLink` 传 **Cfg.Handle**，不是 `&Cfg`。已有消费者 PmicGlinkDxe `0x26C8` 读取 `0xB3E8`，即 link config `0xB3C8 + 0x20`。`0x2E98–0x2EA8` 使用 registration 对象中拷贝的 Remote/Transport；解析 transport 后轮询，输出 `Pending=(link state != 2)`。

Link 通知对象为 0x18 字节：`+00 Transport* / +08 Remote* / +10 UINT32 State / +14 pad`，事件 `0=up、1=down`。`0x47B8–0x47CC` 在栈上组装后调用 `Notify(&Info, Priv)`；不能留存 Info 指针。

**[事实] 注册可能同步产生通知。** `RegisterLink → 0x44F4 → 0x4508 → 0x4758` 会检查已有 link 并执行 callback。回调上下文必须在注册前初始化；回调宜只更新状态，由外层执行 open/请求/关闭。

### 3.4 Open 配置：0x90 字节

| 偏移 | 类型/作用 | 证据 |
|---|---|---|
| `00` | `const CHAR8 *Transport` | PmicGlink `0x25BC` 写 `"SMEM"` 指针 |
| `08` | `const CHAR8 *Remote` | `0x25B0` 写 `"lpass"` |
| `10` | `const CHAR8 *Name` | `0x25A4` 写 `"PMIC_RTR_ADSP_APPS"` |
| `18` | `UINT32 Options`，已有消费者为 0 | 完整 0x90 先清零 |
| `1C` | padding | 64 位布局 |
| `20` | `const void *Priv` | Glink `0x24E0–0x24E4` 拷贝到 channel+70 |
| `28` | `NotifyRx`，六参 | 拷贝到 channel+78 |
| `30` | RX 附加回调槽；最小实现置 NULL | 精确语义未完全证明 |
| `38` | `NotifyRxv`，向量 RX 八参 | 拷贝到 channel+88；`0x3AAC–0x3AE0` 调用 |
| `40` | `NotifyTxDone`，五参 | 拷贝到 channel+90 |
| `48` | `NotifyState`，三参 | 拷贝到 channel+98 |
| `50` | RX intent request callback | NULL 时 `0x3974–0x3984` 装默认 false |
| `58` | 远端 TX 可用 intent 通知，`NotifyRxIntent(Channel,Priv,UINTN Size)` | NULL 被接受，但最小可靠发送门控应接此通知 |
| `60` | RX signals callback | NULL 时装 no-op |
| `68` | `NotifyRxAbort`，三参 | 拷贝到 channel+B8 |
| `70` | 另一个回调槽，拷贝到 channel+C0 | 尚未找到调用点，不猜用途 |
| `78` | UINT32 配置项，拷贝到 channel+CC | 名称未证明 |
| `7C` | padding | 64 位布局 |
| `80/88` | 两个 provider 指针 | 仅 Options bit1 置位时读取 |

通用 open `0x243C–0x2474` 检查 config、Remote、Name、NotifyState 非空；SMEM 校验 `0x395C–0x3998` 另要求 `NotifyRx 或 NotifyRxv` 以及 `NotifyTxDone` 非空。

PmicGlinkDxe `0x2574–0x25E0` 先清零 0x90，仅设置 `00/08/10/28/40/48`。字符串文件偏移：`0x9026=SMEM`、`0x9020=lpass`、`0x900D=PMIC_RTR_ADSP_APPS`。其余字段可按最小已知契约保留为 0/NULL，不能套其他机型结构。

### 3.5 回调的真实参数

```c
void NotifyRx(Channel, Priv, PktPriv, const void *Data,
              UINTN Size, UINTN IntentSize);
void NotifyTxDone(Channel, Priv, PktPriv, const void *Data, UINTN Size);
void NotifyState(Channel, Priv, UINT32 Event);
void NotifyRxIntent(Channel, Priv, UINTN Size);
void NotifyRxAbort(Channel, Priv, PktPriv);
```

- **Rx 六参**：Glink `0x3BD0–0x3BE0` 加载 `x0=channel`、`x1=priv`、`x2=pktPriv`、`x3=data`、`x4=收到的长度`、`x5=intent 容量`。已有消费者 `0x27A0` 保存六参，并用 x3/x4 解析消息。
- **TxDone 五参，不是四参**：`0x3648–0x365C` 从 channel+90 取 callback，设置 x0/x1，`ldp x3,x2,[txdesc,#8]` 后还执行 `ldr x4,[txdesc,#0x28]`。消费者 `0x2370` 也是五参函数。
- **State**：事件 0=connected（`0x3ED8–0x3EE8`）、1=local-disconnected（`0x89F8–0x8A04`）、2=remote-disconnected（`0x8ACC–0x8ADC`）。消费者 `0x2850` 在事件 0 时投递六个 4096 B RX intents，见 `0x28C4–0x28EC`。
- **RxAbort 三参**：`0x8934` 从 channel+B8 取 callback，`0x89CC–0x89D8` 传 `channel/priv/queued intent pktPriv`；NULL 被接受。

RxDone 必须传回本次 callback 的原始 **Data 指针**，不是 PktPriv，也不是数据副本地址。`0x2978–0x2A14` 正是按 Data 指针查找已交付 intent。

`RxDone(...,TRUE)` 会复用该 intent：`0x2A64` 检查 Reuse，`0x2A6C–0x2A80` 放回可接收队列；false 分支释放缓冲/描述符。随后 `0x2AAC–0x2AC0` 发 transport RX_DONE。每包既 reuse 又新投 intent 会无故增长池。

#### 远端 intent 到达、复用及 first-fit 顺序

**[事实] OpenCfg `+58` 的通知是三参 `VOID NotifyRxIntent(Channel, Priv, UINTN Size)`。** `0x2518–0x251C` 将它存到 channel+A8；调用点：

```asm
3544 ldr x3, [x19, #0xa8]  ; callback
354c ldr x1, [x19, #0x70]  ; Priv
3550 mov x0, x19           ; Channel
3554 ldr x2, [x20, #0x18]  ; intent 容量，UINTN
3564 br  x3
```

新广告由 `0x3434` 建立 descriptor（`0x34B0` 保存 Size 到 intent+18），`0x34D4` 跳入 `0x34F0`。`0x3518–0x3520` 先把 intent 加入可用队列，解锁后才执行上述通知。

**[事实] 可用队列是 append-tail，发送采用从队首开始的 first-fit。** 这支持实现一个按通知到达顺序保存 Size 的影子 FIFO：

- `0x5378 str xzr,[x1]` 把新节点 next 清零；`0x537C` 取队尾；`0x5388` 写 `oldTail.next=newNode`（空队列则写 head）；`0x5390` 写新的 tail。因此 `0x3520` 是尾插，不是头插或按容量排序。
- `0x3248–0x3298` 的远端 intent 选择：`0x3268 → 0x53F8` 取 head；`0x3274` 取节点容量；`0x3278 cmp capacity,requested`；`0x327C b.hs` 命中。否则 `0x3284 → 0x5400` 取 next，继续扫描。
- 命中后 `0x3298 → 0x53A0` 只从链表删除该节点，保留其他节点的相对顺序。因此影子 FIFO 必须消费**第一个容量足够**的项；把 24/28 B 分成两个独立计数，可能与原生挑选顺序不同。

**[事实] 远端 RX_DONE_REUSE 会重新产生同一通知。** `0x365C` 先执行 TxDone，`0x3660` 检查远端返回的 reuse；非零通过 `0x3680 → 0x34F0` 把该 intent 尾插，再通知可用。非 reuse 分支 `0x3684` 释放，不通知，除非远端另发新广告。这是**远端接收我方 TX 的 intent**；本地 `RxDone(TRUE)` 归还的是我方 RX，不代表 TX ready。

`Options=0` 且没有容量足够的远端 intent 时，`0x3124–0x3134` 直接返回底层 `-5`，不会主动请求 intent。Connected 不能替代 ready。应在 Open **之前**清空影子队列，在每次 Tx 前有界 Poll 等待 first-fit；调用 Tx **之前**删除相同影子项，避免同步回调带来的新 credit 被事后清除。收到断开或确认关闭后再重建状态。不应对其他发送错误恢复无差别重试。

`0x3534–0x3584` 另有“库内部正在等待 intent”时直接唤醒 waiter、绕过通知的分支；当前最小客户端使用 `Options=0`，不启用该主动申请/阻塞等待路径。若将来修改 Tx options，需要重新审查影子队列的完整性，不能沿用这一条件证明。

### 3.6 发送错误、异步关闭与生命周期

**Tx 返回错误不保证已经放弃 Data/PktPriv 所有权。** 这是实现必须处理的实际分支，不是对外部环境的假设：

1. `0x26C0` 构建 TX descriptor 并保存原始 Data/PktPriv 指针。
2. `0x39B4 → 0x3080` 先获取远端 intent。
3. `0x30D0–0x310C` 把 Data/PktPriv 复制到 intent，并把 intent 加入 pending TX 队列。
4. 此后 `0x39E4–0x3A04` 才调用 transport Tx；transport 的非 0 返回会向上传递。
5. 所检查路径没有因为这个返回错误就撤销前面 pending intent 中保存的原始指针。

因此，不能对**所有** Tx 错误一概清 `InFlight`、覆盖该 buffer、重试发送同一 buffer。保守规则是：一次调用可能入队后，保存 packet 到匹配 TxDone 或已确认 local close 完成；只有已证明未入队的特定错误才可立即释放。超时同样不能被理解为“ADSP 没有收到/没有执行”。

**Close 是异步操作。** `0x2624–0x2660` 改状态并发送 transport close；真正 local-disconnected 是 `0x88C8–0x8A04` 收到关闭确认后回调。Close 返回成功不代表可以卸载 callback 或释放上下文。常驻 DXE、静态 packet 和 state 可以覆盖失败关闭后的生命周期。

**[事实] 超时后不能反复发 Close 来等待原 ACK。** `0x2624–0x2628` 首次把本地状态改为 4（closing）；`0x2610–0x261C` 只接受 2/3，再次关闭状态 4 将在 `0x266C–0x2678` 返回 `-7`，不负责替上层轮询迟到 ACK。实现应单独保存 CloseRequested：发起一次后持续或下次重入时只 Poll；收到事件 1 后才能清 Channel/packets/CloseRequested 并注销 link。首次 transport 错误也可能已越过状态转换，应保守继续保留上下文并 Poll。

Open 的 State callback 应使用传入的 Channel 参数投递 intents，不依赖外层全局 Channel 输出已经赋值。最小消费者通常在 poll 后收到回调，但不应把这种时序当 ABI 保证。

**[推断/工程约束]** 同一 transport/remote 上不要同时打开第二个相同本地 channel name；`0x3DF8–0x3E08` 有重复本地打开返回底层 `-11` 的分支。独立通道客户端必须确认原 PmicGlinkDxe 未占用该名字；不能用相同名字绕过已有驱动的 RX 过滤而忽略占用。

### 3.7 消息层和退出阶段的边界

报告 04 已给出 24 B USB GET/SET 请求及响应，二者 property 偏移不同。传输 ABI 不替代消息校验：匹配 owner/type/opcode/property、精确长度、remote ret_code；运输完成不等于消息 ACK，也不等于真实 VBUS。

没有事务 ID 的同 opcode/property 请求，可能受到此前超时请求迟到应答影响。供电 OFF 尤其不能仅凭一个同名 SET ACK 宣称已关闭；需要独立可辨认的 GET/状态确认，并保留未确认所有权。恢复普通属性时也不能只清本地 Changed 标志而丢弃未确认写入。

原厂正常拔出还依赖通知订阅与 `type=2/opcode=0x07/notification=0x51`，见报告 04 §5.2/6.2。只实现 GET/SET 而忽略通知，不能宣称已经具备原厂的热插拔/附件关闭行为。

**GLINK Tx 有池分配。** `0x272C–0x2738` 分配 0x58 字节描述符；allocator `0x4F5C–0x4F84` 调 `gBS->AllocatePool(EfiBootServicesData,...)`，并清零。RX/关闭路径也有释放。因此“ExitBootServices 回调不直接分配”不等于整个调用链不改变内存图。

本机 [DxeMain.c](../../Mu-Silicium/Mu_Basecore/MdeModulePkg/Core/Dxe/DxeMain/DxeMain.c#L778) 的 `CoreExitBootServices`：第 790 行先发 BeforeExitBootServices，第 802 行才检查并终止 memory map；第 789–792 行又保证此事件**只发一次**。结论：

- 在该事件内做 GLINK 调用仍处于 memory-map 终止之前；并非 ExitBootServices 完成之后继续使用 BS。
- 调用链的分配/释放可能使 loader 传入的 MapKey 过期，loader 需要重新取 map 后重试。
- 首次事件里关闭失败，不能指望第二次 ExitBootServices 自动重发该事件。该事件是后备尝试；正常 Stop 应尽可能在调用方还能处理失败时完成。
- callback 返回类型为 void，记录关闭失败本身不能阻止后续 ExitBootServices 成功。不能把“一次尝试”文案写成已验证的关闭保证。

## 4. SPMI UEFI 协议

### 4.1 GUID、revision、vtable

SPMI GUID **`FA5F306B-F47D-4AC4-A47D-882F8204EC30`**，文件 `0x7058`；接口 `0x7098`，`UINT64 Revision=0x10003`。`0x17B4–0x17D8` 安装二者。PmicDxe `0x25FD4` 定位本镜像 `0x3B148` 的同 GUID，保存接口到 `0x43418`。

**传 This；返回值是 UINT32 底层状态码，0 成功。** 下表 DWORD 宽度由 w 寄存器保存/转发直接确认，精确 C 枚举名称不作声称。

| 槽位 | 函数 | 参数（首参均为接口 This） |
|---|---|---|
| `+08` | `141C` | `Read(This,UINT32 BusId,UINT32 Sid,UINT32 Priority,UINT32 Address,UINT8 *Data,UINT32 Len,UINT32 *BytesReadOptional)` |
| `+10` | `14DC` | `Write(This,BusId,Sid,Priority,Address,const UINT8 *Data,UINT32 Len)` |
| `+18` | `157C` | `Rmw(This,BusId,Sid,Priority,Address,UINT32 Data,UINT32 Mask,UINT8 *Readback)` |
| `+20` | `162C` | command 包装器；本镜像库实现 `2B44` 固定返回 `0xB` |
| `+28` | `16B4` | 库函数 `2D60`，中断/arbiter 清理类，精确公有名未证明 |
| `+30` | `170C` | `MapChannel(This,BusId,Sid,PeripheralId,UINT16 *Channel)`；语义名为推断 |

Read 包装器 `0x141C–0x14D8` 保存 x1..x7，移去 This 后传库函数；`0x14A8` 检查 BytesRead 非 NULL 才写出。Write `0x14DC–0x1578` 同样先检查 This。

消费者 PmicDxe `0x26040–0x2607C` 从协议 `+08` 取函数，右移参数并把接口放 x0；`0x2609C–0x260D4` 调 `+10`，`0x260F4–0x26138` 调 `+18`。这与 PMIC GPIO 无 This ABI 不同。

### 4.2 Bus / SID / PMIC 地址换算

**Bus、SID 和 PMIC 地址是独立参数，不把 SID 拼进 Address。**

- PmicDxe 单总线便捷 helper `0x11100` 设置 `BusId=0`；`0x11118`/`0x11238` 的实际读写使用显式 BusId/SID、`Priority=1`、`Address & 0xFFFF`。
- SPMI 库 `0x2730` 保存 operation/priority/bus/sid/address；`0x276C` 取 bus 低 8 位，`0x2774–0x2780` 做配置 bus-count 检查。
- `0x2800 ubfx w20,w21,#8,#8` 提取外设号，`0x2814 and w8,w21,#0xff` 提取外设内 offset。
- `0x284C–0x2858` 调 `0x34C8(BusContext,Sid,PeripheralId,Owner,&Channel)`，查 arbiter 映射；`0x34F4` 对照表中 SID 字节。
- 后续硬件命令使用 arbiter channel 和外设内 offset。调用者不传物理 MMIO 地址，也不自行构造 arbiter channel。

### 4.3 RMW 顺序与补丁范围

**Data 在 Mask 前。** `0x157C` 把原 x5 当 Data、x6 当 Mask；库 `0x2B4C` 保存 Data/Mask，`0x2BC8` 计算 `Data & Mask`，`0x2BE4` 计算 `Old & ~Mask` 后合并并写 1 byte。成功的 `0x2C00` 无条件写 Readback，因此该指针应非 NULL。

patched SPMI 与原版只在 `0x2DA8–0x2DAF` 相差 8 字节，不涉及这里的 vtable、Read/Write/RMW 实现。本文恢复 ABI，不授权或建议写任何未从原厂契约确认的 PMIC 地址。

## 5. PMIC GPIO：真实 getter buffer 和 setter

GUID `4BC5C6D7-4CA4-8835-D1BC-D29CC2025D4A`，PmicDxe `0x3B0B8`；接口 `0x3B410`，`UINT64 Revision=0x30000`。14 槽均不传 This；`0x1B24–0x1CE0` 的包装器将底层非 0 统一映射为 `EFI_DEVICE_ERROR`。

### 5.1 撤回旧 SetConfig 命名

`+18 → 0x1B64 → 0x122B8` 只读 GPIO STATUS `+08`、MODE_CTL `+40`，然后 `0x12390 str w8,[x19]` 输出一个 UINT32。若输入状态不可判定则值 2，否则为 STATUS.bit0 的 0/1。该函数不是配置 setter，没有配置结构输入和寄存器写。

其余未知槽已检查：`+20/+28/+30/+38` 属于中断配置/状态操作，不是可以用于恢复 GetConfig buffer 的批量 SetConfig。禁止把保存的 GetConfig buffer 传到 `+18`“还原”。

### 5.2 GetConfig 输出布局：至少 0x24 字节

调用 `+68 → 0x1CA4 → 0x12A0C`，第三参为输出 buffer。应先清零，因为某些字段按方向有条件写入；只有成功返回后才能解释相应字段。

| buffer 偏移 | 类型 | 真实来源 | 指令证据 |
|---|---|---|---|
| `00` | BYTE + 3 padding | Enable=`reg46 >> 7` | `12C0C–12C18` |
| `04` | UINT32 | Mode=`reg40 & 3` | `12B60–12B68` |
| `08` | UINT32 | Vin=`reg41 & 1`，对部分 subtype 可能有损 | `12AC0–12ACC` |
| `0C` | UINT32 | OutType=`(reg45 >> 4) & 3` | `12B00–12B14` |
| `10` | UINT32 | InputStatus，只有 Mode=0/2 时调 `122B8` 填 | `12C20–12C40` |
| `14` | UINT32 | Drive 的 API 枚举；硬件 0/1/2/3 映射 API 3/0/1/2 | `12B18–12B2C`；`125F8–12610`；表 `36AD0` |
| `18` | UINT32 | Pull=`reg42 & 7` | `12A80–12A8C` |
| `1C` | UINT32 | 非零 Mode 为 `reg44 & 0xF`；输入 Mode 从 reg43 的 DTEST 字段转换 | `12B9C–12BD8`；`12C74–12C88` |
| `20` | UINT32 | 原始 `reg43.bit7` | `12BA8–12BAC` |

**输出电平 reg44.bit7 没有包含在这个结构中。** GetConfig 读取 reg44 后只保留低 4 位；`+10` 是输入状态，`+20` 来自另一寄存器 reg43。需要完整原样恢复时，必须另有可信的原始 latch 保存方案，不能猜 buffer 中某个 1 就是 output-high。

### 5.3 已核对真实 setter：没有空成功桩

签名均为 `EFI_STATUS(UINT32 PmicIndex,UINT32 ZeroBasedGpio,UINT32 Value)`。

| 槽位 | 包装器 → 实现 | 寄存器 RMW/参数 |
|---|---|---|
| `+08 Enable` | `1B24 → 12138` | `reg46, mask80`；byte Value==1 时置位，否则清 |
| `+10 Mode` | `1B44 → 121B8` | `reg40, mask3`，Value≤3 |
| `+40 VoltageSource` | `1C04 → 123A8` | `reg41, mask7`，有 subtype 条件 |
| `+48 OutType` | `1C24 → 1249C` | `reg45, mask30, Value<<4`；Value≤2 |
| `+50 OutputLevel` | `1C44 → 12234` | `reg44, mask80, Value<<7`；**只接受 0/1，2 报错** |
| `+58 Drive` | `1C64 → 12518` | `reg45, mask3`；API 0/1/2 → HW 1/2/3 |
| `+60 Function` | `1C84 → 1269C` | `reg44, mask0F`；Value≤9 |
| `+70 Pull` | `1CC4 → 12CB0` | `reg42, mask7`；Value≤5 |

例：`SetFunction` 的 `0x126D4–0x12704`、OutType 的 `0x124D4–0x12504`、Drive 的 `0x12550–0x12590` 都实际跳入 PMIC RMW helper `0x112C0`；不是 `mov x0,xzr;ret`。Drive 映射的跳表在 `0x36ABD`，对应代码 `0x125F0/0x12684`。

GPIO 寄存器表 `0x3BB80` 为 UINT16 数组：stride=`0100`、subtype=`05`、STATUS=`08`、MODE=`40`、VIN=`41`、PULL=`42`、DIG_IN=`43`、DIG_OUT=`44`、TYPE/DRIVE=`45`、ENABLE=`46`。协议 GPIO 参数为 0 基；板级 PMIC/SID 的适用事实仍应由 DT 与已有真机记录约束，不试探相邻引脚。

## 6. PmicDxe 的 Type-C/source/CC 可用性

**[事实]** UsbPwrCtrl 的 source-current 路径：`+48 → 0x4A94`，type2 转 `0x5450`，该处从 charger 接口取 `+38`。PmicDxe 接口 `0x412C8+38=0x29BC8`，函数为 `mov x0,xzr;ret`。所以该公开路径不能作为已经设置 source current 的证据。

charger `+148=0x2A5B0 / +150=0x2A5B8 / +158=0x2A5C0` 也为空成功桩。Type-C status 依赖的 `+138=0x2A418 / +140=0x2A4F4` 是读取包装器，不是 CC/source 输出控制。

读取包装器本身也不能一概信任：`0x2A458` 对一类 PMIC 调 `0x308E8`，`0x2A52C` 调 `0x308E0`；二者都是 `mov w0,wzr;ret`，没有填写 caller 已清零的局部 buffer。family `0x59/0x4C/0x5A` 分支因此可能以 success 报告零值；family `0x56/0x47` 的 fallback `0x305D4/0x30758` 才包含真实状态读。具体运行时 PMIC family 不能由协议返回 success 反推。

内部 `0x30864` 确有一个按 descriptor 计算地址的 RMW helper（mask4、value<<2），但其公有 source/CC 契约和对本机 PMIC 的适用性没有证明，不能跳 RVA 直接调用。

**结论范围**：本轮未找到可直接复用、已证明适合 pista 的公开 PM8550 OTG/CC 写 ABI；这不排除 ADSP 按消息契约执行真实硬件控制，也不构成新增未知寄存器写的理由。

## 7. 本机头文件佐证与未提供的定义

本机 Mu-Silicium Qualcomm Include 中未找到 `EFI_SPMI_PROTOCOL`、PMIC GPIO config 或 GLINK 专用头；本文不声称它们由现成头文件声明。实际私有布局来自上述同版本二进制及消费者。

可引用的现有类型和错误码定义：

| 路径/行 | 佐证 |
|---|---|
| [AArch64/ProcessorBind.h:95](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/AArch64/ProcessorBind.h#L95) | UINT32 为 unsigned int，下一行为 INT32=int |
| [ProcessorBind.h:111](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/AArch64/ProcessorBind.h#L111) | UINTN 为 UINT64 |
| [ProcessorBind.h:178](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/AArch64/ProcessorBind.h#L178) | AArch64 EFIAPI 定义 |
| [Base.h:834](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/Base.h#L834) | BOOLEAN 1 B、UINT32 4 B、UINT64 8 B 的 static asserts |
| [Base.h:1044](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/Base.h#L1044) | RETURN_STATUS=UINTN；1055 行 ENCODE_ERROR 置最高位 |
| [Base.h:1248](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/Base.h#L1248) | RETURN_COMPROMISED_DATA=ENCODE_ERROR(33) |
| [UefiBaseType.h:31](../../Mu-Silicium/Mu_Basecore/MdePkg/Include/Uefi/UefiBaseType.h#L31) | EFI_STATUS=RETURN_STATUS；145 行 EFI_COMPROMISED_DATA 别名；163 行 EFI_ERROR |
| [EFIChargerEx.h:57](../../Mu-Silicium/Silicon/Qualcomm/QcomPkg/Include/Protocol/EFIChargerEx.h#L57) | 另一个 ChargerEx 协议 revision；62 行 GUID；117/190 行展示无 This 的 getter 协议风格 |

最后一项的 ChargerEx GUID 为 `6EDC8A6D-2663-43CD-90FF-4621FFD10DF5`，与本文 charger `AE6AE96E...` 不同；只能佐证头文件中确有这种接口风格，不能拿它的槽位替代另一协议。

## 8. 实现核对清单与未验证项

1. GLINK vtable、config 大小及关键 callback 偏移用 static asserts 固定；方法不加 This，SPMI 则必须加。
2. 所有 GLINK 调用提供 INT32 输出并双检；Poll 失败应被记录/传播，不能仅凭本地 flag 当连接成功。
3. Link 注册前初始化上下文，按 cfg.Handle 轮询和注销；Open/State 回调考虑同步重入时序。
4. 发送 packet 的寿命覆盖 TxDone 或已确认 channel 关闭；Tx 错误、timeout 不等于未持有或未执行。
5. Rx 无论消息是否相关，都归还原始 Data；避免重复增加 intents；关闭成功返回不等于 close ACK。
6. 消息匹配、通知订阅、OTG_DISABLE、供电 OFF 的独立确认属于原厂消息契约；不能由 ABI 存在替代。
7. EBS 是一次后备清理机会，且 GLINK 内部会分配/释放内存；不作“无分配”“关闭失败自动重试”等不实保证。
8. 常驻回调避免悬空代码指针，但并不延长 Boot Services 在 ExitBootServices 成功后的可用性。
9. 本轮没有真机证明 ADSP 链路、source 数据角色、USB 卷枚举或 Windows 接受 ACPI；这些应分别记录，不合并成一个 success。
