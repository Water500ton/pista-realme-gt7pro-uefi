# 14 · 最新交接：OTG 已接入，最终测试接线与 EBS 收尾待完成

> **已继续完成（2026-12-01 09:50）**：测试接线与 EBS-return 策略已经完成。最终完整回归为 **63 项全过**（8 ACPI + 55 OTG），最终 RELEASE 镜像已重建并与源码 staging 一致。当前仍未操作手机，仍未验证实际 5 V / U 盘 / Windows。

> 暂停时间：2026-11-30 23:13（Asia/Shanghai）。用户最新指令：“立刻写交接文档，准备下一个会话”。已按此停止继续实现、编译和测试。
> 工作区：`/home/Water500t/windows`；仓库：[pista-realme-gt7pro-uefi](..)。
> **下个会话先读本页，再读 [13 · 实现说明](13-OTG实现与验证.md)、[04 · 原厂契约](re/04-原厂OTG路径与GLINK契约.md)、[05 · UEFI ABI](re/05-UEFI-SPMI与GLINK协议.md)。旧交接 12 已标历史，不能再把其中未知 OTG_EN 推断当事实。**

## 1. 当前状态：不要误报已完成

| 项目 | 确切状态 |
| --- | --- |
| 原厂 OTG 控制路径 | 已找到 realme 官方 GT7 Pro V/B 源码并交叉核对，有固定 commit 与行号 |
| Windows 入口按需 OTG 驱动 | 已实现并接入，包含通信、源角色门控、500mA 初测、电压核验与清理 |
| 前一版故障注入测试 | 49 项已通过；最终扩展后为 **55 项全过**，真实 C + MdePkg/X64 + ASan/UBSan |
| 固件完整 RELEASE 构建 | **最终已完成**，镜像结构和按需 OTG/FREEFORM GLINK 校验通过 |
| 当前最终镜像 | [Mu-pista.img](../dist/Mu-pista.img)，4,771,840 B，与最终源码 staging 一致 |
| 真机 | **本会话完全未操作手机，未 fastboot boot、未 flash、未切槽；未证明实际出 5 V、U 盘枚举或 Windows PE 启动** |
| Git | 保留所有原有未提交改动；本轮也未提交、未推送 |

镜像 SHA-256（最终重建）：

```text
ff6b5a6bb29d86b5312d8e1b304f043041f9d0100a53b7212b1c6ce90b6d2dbd
```

暂停前用字节比较确认：核心 [PistaUsbOtgDxe.c](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.c)、[Glink.h](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/Glink.h)、[PistaAcpi.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.c)、[PistaUsbOtg.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaUsbOtg.c) 均与最终构建 staging 源一致。

## 2. 最重要的原厂结论

**pista 的 `qcom,otg_boost_src=0` 选择 PMIC/ADSP 分支。`EXTERNAL=1` 才由 AP 拉 OVP→booster 两个 GPIO。**

原交接“SetVbusEn 空桩 ⇒ 还缺第三步未知 PMIC OTG_EN/FET”的推论已撤回。空桩只证明那条 UEFI API 无动作。实际 PMIC/外部 IC 寄存器及内部时序由闭源 ADSP `charger_pd` 执行；公开 AP 内核没有给出地址、mask 和写入顺序。本轮没有编造寄存器，也没有继续盲试 GPIO。

原厂真实契约：

```text
SMEM / lpass / PMIC_RTR_ADSP_APPS
owner = 0x800A
USB GET = 0x32 / SET = 0x33 / type = 1
请求24 B = hdr(owner,type,opcode) + battery_id(0) + property + value
响应24 B = hdr + property + value + ret_code(0表示成功)
订阅28 B = hdr(owner,type=2,opcode=0x04) + 四个零u32
异步通知16 B = hdr(owner,type=2,opcode=0x07) + notification
  0x50 = OTG_ENABLE/source请求，0x51 = OTG_DISABLE
```

USB 属性：AP_ENABLE=`0x11`、SWITCH=`0x12`、CID=`0x15`、TYPEC_MODE=`0x16`、VBUS_ENABLE=`0x18`、CURRENT=`0x40`（mA）。不要混用 OEM CURRENT=`0x3b` / VBUS=`0x13`；OEM opcode 为 `0x300/0x301`，受 `oplus,soccp_support` 控制，当前完整原厂 DT 没有该属性。

顺序：订阅 → AP_ENABLE=1 → 读 CID，非零才 DRP=0 → SWITCH=1 → 等远端 0x50 → CURRENT=500mA（本轮初测策略，原厂正常板级默认1250mA）→ 再检查外部VBUS → VBUS_ENABLE=1 → ACK后读到4.4–5.5V → StartController(host)。

完整源码证据与公开 URL 在 [04 报告](re/04-原厂OTG路径与GLINK契约.md)。参考源码在工作区 sibling [otg-source-research-20261130](../../otg-source-research-20261130)，不是固件源树，也未修改参考源码。

## 3. 本轮新增/修改的关键文件

| 文件 | 作用 |
| --- | --- |
| [PistaUsbOtgDxe.c](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.c) | 常驻状态、GLINK、请求/回包、限流/供电、关闭、角色恢复、100ms监控、EBS后备 |
| [Glink.h](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/Glink.h) | 精确 GLINK ABI；包括 `NotifyRxIntent` +0x58 三参 |
| [PistaUsbOtgDxe.inf](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf) | `Depex FALSE`，仅 Windows 应用按需 LoadImage/StartImage |
| [PistaUsbOtg.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaUsbOtg.c)、[PistaUsbOtg.h](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaUsbOtg.h) | Windows 应用的薄客户端与私有协议 |
| [PistaAcpi.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.c) | 删除原来的邻脚试写、重复升压和空桩调用，改 Start/Stop；保留 ACPI 自检/枚举/启动 |
| [PistaAcpi.inf](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.inf) | 编入客户端、FV协议依赖 |
| [DXE.inc](../overlay/Platforms/Realme/pistaPkg/Include/DXE.inc)、[pista.dsc](../overlay/Platforms/Realme/pistaPkg/pista.dsc) | 新驱动接线；原始 GlinkDxe 作为 FREEFORM PE，保持不全局派发 |
| [check_image.py](../tools/check_image.py) | 检查实际镜像：新驱动 FALSE/END DEPEX、GLINK FREEFORM原始PE、Windows应用均存在 |
| [verify_overlay.py](../tools/verify_overlay.py) | 静态接线与门控校验；原 ACPI 检查保留 |
| [test_usb_otg.py](../tests/test_usb_otg.py)、[usb_otg_host.c](../tests/usb_otg_host.c) | 编译真实驱动的 host 故障注入，**最后接线未完成** |
| [13 实现说明](13-OTG实现与验证.md)、[04 报告](re/04-原厂OTG路径与GLINK契约.md)、[05 报告](re/05-UEFI-SPMI与GLINK协议.md) | 原厂证据、ABI与当前实现说明 |

本轮前镜像和应用基线已备份到 [out/otg-baseline-20261130](../out/otg-baseline-20261130)，在忽略目录内。不要删除或覆盖用户原先 ACPI 等未提交工作。

## 4. 已经修好的原生 GLINK 陷阱

这些是有反汇编证据的问题，勿在收尾时退回旧写法：

1. **Tx 返回错误也可能仍持有 Data/PktPriv。** 只发送一次，packet 保持 InFlight，等匹配 TxDone 或 local-close ACK 才释放；不能对任何非零返回一律清位/覆盖/重试。
2. **Connected 不等于有 remote TX intent。** OpenCfg +0x58 的 NotifyRxIntent(Channel,Priv,Size) 在新广告和远端 RX_DONE_REUSE 时调用。本实现用 `mTxIntents[64]` 按到达顺序记录大小，Property 找第一个足够容纳24/28B的条目；与 native append-tail / first-fit 一致。无可用项就有界 poll，不能盲发。
3. **Close 进入 closing 状态4后再次 Close 会返回 -7。** `mCloseRequested` 使 Close 只发一次，后续 Stop/Start cleanup 继续 poll 晚到 ACK，event1才清上下文。
4. **GPIO +0x18 不是 SetConfig。** 它是输入状态 getter；GetConfig 不含输出锁存电平，不能据前6字节变化声称已输出高电平。新实现不走这条 GPIO 试验路径。
5. **USB_CONFIG 全局实例 Mode 不是真实控制器 Mode。** 查 Selector=0 的控制器共享实例，保存+0x8c；普通退出恢复旧模式。EBS后备关闭仅保留 host 数据角色给OS。

[05 报告](re/05-UEFI-SPMI与GLINK协议.md) 已更新到345行，包含新 intent/first-fit/重复Close证据。独立逆向代理已确认当前 shadow intent 与 native 策略、mCloseRequested 修复均正确。

## 5. 立即接手的第一件事：修测试接线及 EBS case

测试子代理在收尾时工具连接关闭，明确声明**最后版本尚未运行通过**。不要重复它较早的“49项通过”作为最终结论。当前测试已有 native first-fit mock、延迟/缺失/过小 intent 模型，剩下是以下具体接线。

### 5.1 C dispatcher readiness 场景

已完成：`delayed-intent`、`no-intent`、`small-intents`、`tiny-intents` 已接入 [usb_otg_host.c](../tests/usb_otg_host.c) 和 [test_usb_otg.py](../tests/test_usb_otg.py)。

## 5.2 EBS-return 策略

已完成：`mEbsSeen` 防止同一 UEFI 会话在一次 BeforeExitBootServices 后重新开启 OTG；普通 Stop 仍可恢复菜单角色；测试已验证再次 Start 返回 `EFI_ABORTED`，不新增 GLINK/boost/host 操作。


## 6. 补完后验证顺序

```bash
cd /home/Water500t/windows/pista-realme-gt7pro-uefi
python3 -m unittest discover -s tests -p test_usb_otg.py -v
python3 tools/build_acpi.py --check
python3 -m unittest discover -s tests -v
python3 tools/verify_overlay.py
python3 tools/patch_drivers.py --check
./scripts/build.sh RELEASE > build_otg_handoff_resume.log 2>&1
python3 tools/check_image.py --img dist/Mu-pista.img
git diff --check
```

Host 测试使用真实 MdePkg Include/X64、`-fshort-wchar`、`EFIAPI ms_abi`、ASan/UBSan。可用 `PISTA_MDE_INCLUDE` 指定头文件目录；本机已有 [Mu_Basecore](../Mu-Silicium/Mu_Basecore)。不要用只检查字符串的测试替代真实C执行。

ARM64 独立语法检查本轮多次通过，最新一次包含 remote-intent 门控，使用 clang 的 AArch64 target、真实 MdePkg头、`-Wall -Wextra -Werror -Wno-unused-parameter -fsyntax-only`。最后mEbsSeen改动仍应随全构建验证。

三个已完成后台构建job都已收集，均exit0，没有仍在运行的构建。日志依次是 [build_otg_release.log](../build_otg_release.log)、[build_otg_final.log](../build_otg_final.log)、[build_otg_checked.log](../build_otg_checked.log)。早先日志中的 `*.pdb` copy失败被make忽略，是调试符号缺失，编译/链接/55项PE验证/最终镜像结构均成功；不能把它误报成构建失败，也不能据此省略最新源码重建。

## 7. 仍然必须保留的真机能力边界

- ADSP `charger_pd` 在UEFI阶段是否已运行未知。代码只按需载入本地GLINK，不启动/重置ADSP，不刷分区；链路/通道不可用就失败退出。
- AP_ENABLE、CURRENT、VBUS_ENABLE 的 **GET支持未从公开HAL调用实例证明**。实现把GET当作保存/恢复的严格门槛；固件不支持就拒绝升压。这是已知可用性限制，不能盲目删门槛并改未知寄存器。
- USB_VOLT_NOW原始单位µV已由原厂源码确认；source时是否真测到座子输出，4.4–5.5V验收是否适用，仍待真机。
- 已有PmicGlinkDxe若占用同名channel，独立客户端可能打开失败；不强拆旧channel。
- BeforeEBS只有一次 best-effort关电；GLINK内部有pool分配/释放，会改变MapKey，loader需重取内存图重试；回调失败不能阻止OS接管。新Start在已经经历EBS后拒绝再开boost，以避免没有后备关电的重入。
- 关闭VBUS可能影响EBS后PE继续读USB；Windows电源驱动/接管仍需设计和实测。不能宣称已能启动Windows。

## 8. 安全操作与下一轮真机验收

保持用户既有约束：**不切A/B，不碰 recovery_a / xbl / abl / modem / efs；此阶段只 fastboot boot，不 flash。** 本轮没有任何手机操作。

补完最新测试、重建并核对源码一致后，才交付最新测试镜像。临时启动命令：

```bash
/usr/bin/fastboot boot /home/Water500t/windows/pista-realme-gt7pro-uefi/dist/Mu-pista.img
```

拔掉电脑线，接普通OTG与低功耗U盘，音量上进菜单选 `Windows (ACPI)`。500mA初测不用移动硬盘作负载。记录屏幕 op/prop、source通知、电压、`USB=1` 和关闭读回；不拿接口成功返回代替实际供电。

基础镜像不含重新打包的原机Android内核载荷，**不要直接替换已经安装的96MiB双启动镜像**。原镜像备份仍在 [基线目录](../out/otg-baseline-20261130)。
