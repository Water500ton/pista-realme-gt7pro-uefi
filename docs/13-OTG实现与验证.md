# 13 · Windows 入口 OTG：原厂 GLINK 路径与验证镜像

> **23:13 暂停更新**：用户要求立即写交接并转下个会话。最新状态以 [14 · OTG 实现暂停点](14-交接-OTG实现暂停点.md) 为准：最后测试扩展尚未接线完成，当前核心 EBS 策略又有后续修改，**不能用本页较早的构建/测试记录声称最终源码已通过**。下一步具体修复清单、镜像hash、源码与镜像差异均见14。

> 2026-11-30。本轮已完成 UEFI 实现、离线测试与 RELEASE 编译；**尚未做真机临时启动，尚未证明这份镜像能输出 5 V 或枚举 U 盘**。请把“源码契约已确认”“镜像已编译”和“硬件已工作”分开看。

## 1. 实现依据与对旧交接的纠正

原厂完整 [pista.dts](../overlay/Resources/DTBs/pista.dts#L24953) 指定 `qcom,otg_boost_src=0`。realme 官方 GT7 Pro V/B 两版 HAL 均定义 **PMIC=0、EXTERNAL=1**。pista 的正常 AP 路径通过 `PMIC_RTR_ADSP_APPS` 向 ADSP `charger_pd` 发属性命令；只有 EXTERNAL 分支才直接执行 OVP GPIO→booster GPIO。

因此本轮没有添加一个猜测的 PMIC `OTG_EN` 地址，也不继续使用两脚拉高试验。实际充电器寄存器写与内部时序由原厂 ADSP 服务执行，公开内核未给出它们的实现。完整来源、固定 commit URL 与消息格式见 [原厂契约报告](re/04-原厂OTG路径与GLINK契约.md)；UEFI GLINK/SPMI/GPIO 的二进制证据见 [ABI 报告](re/05-UEFI-SPMI与GLINK协议.md)。旧 [交接 12](12-交接-ACPI与OTG升压.md) 中“还必须补第三步 OTG_EN”的说法已被这些证据取代。

## 2. 固件结构

- [PistaUsbOtgDxe.c](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.c)：常驻、仅 Boot Services 阶段使用的 OTG 状态与清理逻辑。
- [Glink.h](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/Glink.h)：与本仓库原厂 GlinkDxe revision `0x10001` 对齐的私有 ABI，含尺寸/偏移静态断言。
- [PistaUsbOtg.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaUsbOtg.c)：Windows 应用按需加载驱动的薄客户端。
- [PistaUsbOtgDxe.inf](../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf) 的 `Depex=FALSE` 防止全局派发；原始 GlinkDxe 作为 FREEFORM PE 放入 FV，由这个驱动按需启动。Android/Linux 默认入口不加载新供电驱动。
- [PistaAcpi.c](../overlay/Platforms/Realme/pistaPkg/Application/PistaAcpi/PistaAcpi.c) 移除了旧的盲试 GPIO、重复升压、假成功 `SetVbusEn` 与分屏路标诊断；保留 ACPI 自检、卷枚举与 Windows 加载流程。

常驻设计用于处理 GLINK 的异步关闭：Close 返回成功后仍须等 local-disconnected，失败时回调和发送缓冲区必须继续有效，不能随应用返回卸载。

## 3. 开启和退出行为

仅选中 `Windows (ACPI)` 后执行：

1. 找到 USB_CONFIG 的真实控制器实例，保存原数据角色；找到/按需启动 GlinkDxe，等待 `SMEM/lpass` 链路与 `PMIC_RTR_ADSP_APPS` 通道。
2. 通过 USB GET `0x32` 读取在线与电压；有外部 VBUS 就拒绝供电。读取已有 boost 与需要改动的配置，保存初值。
3. 发送通知订阅 `owner=0x800A,type=2,opcode=0x04`，28 B；属性请求 `type=1`，24 B。响应必须匹配 owner/opcode/property、长度与远端错误码；订阅 ACK 单独处理。
4. 设置 AP_ENABLE=`0x11`；读取 CID=`0x15`，CID 非零才设置 TYPEC_MODE=`0x16` 为 DRP=0；打开 SWITCH=`0x12`。
5. **等待远端 OTG_ENABLE 通知 `0x07/0x50`**，不能仅凭“VBUS=0”判定自己应当供电。无通知则保持 boost 关闭。
6. 设置 USB CURRENT=`0x40` 为 **500 mA**（初测策略，原厂板级默认 1250 mA）；再次检查外部 VBUS和 source attachment，发送 VBUS_ENABLE=`0x18`=1，SET opcode=`0x33`。
7. ACK 后读取 USB_VOLT_NOW；只有在 **4.4–5.5 V** 范围内才调用 StartController(host)，随后由应用重新枚举卷、搜索 Windows。

这里没有混用 OEM 的 `CURRENT=0x3b` 或 `VBUS_ENABLE=0x13`。OEM 命名空间的 opcode 是 `0x300/0x301`，并受原厂 `oplus,soccp_support` 开关控制；当前完整 DT 没有该开关。

退出、启动失败或超时：已经尝试开启就标记本驱动拥有的未确认供电，先发 VBUS=0，再独立 GET 确认为 0，随后逆序恢复修改过的属性，每项 SET 后做 GET 比较。普通返回菜单还恢复 USB 数据角色。关闭未确认会打印警告并保留 ownership/callback，不把本地标志清零冒充断电。

成功供电期间每 100 ms 轮询远端消息，收到 `0x51` 或通道断开就尝试关闭。定时回调与 Start/Stop 串行，RX 回调只记录状态，不在其中递归发送新的充电命令。发送前还须等待远端 RX intent 广告，按原生 first-fit 规则匹配 24/28 B 请求大小；“通道已连接”不当作“远端已有接收缓冲”。一次 Tx 即使报错，底层也可能已保留 buffer；缓冲区保持不可变，直到匹配 TxDone 或确认 local close。Close 只发一次，超时后的再次 Stop 继续 poll 晚到 ACK，避免原生 closing 状态拒绝重复 Close。EBS 失败返回后，普通 Stop 能恢复角色，新 Start 会重启轮询监控。

## 4. 验证范围与明确限制

已做：

- 三个新增/修改 C 源使用真实 MdePkg ARM64 头进行 `clang -Wall -Wextra -Werror -fsyntax-only` 检查。
- [host 故障注入测试](../tests/test_usb_otg.py) 编译**真实驱动 C**，使用真实 X64 EFI ABI、ASan/UBSan，模拟回包、角色、电压、发送错误和异步关闭；它不模拟实际 SPMI/ADSP 硬件。
- 原有 8 项 ACPI 离线回归。
- overlay 接线校验；镜像解压后核对 OTG 驱动的 FALSE/END DEPEX、FREEFORM 原始 GlinkDxe PE、Windows 应用均在 FV。
- `./scripts/build.sh RELEASE` 成功，镜像结构通过校验，3 MiB 主 FD；FVMAIN 106 个 FFS。

尚未证明：

- UEFI 阶段 ADSP `charger_pd` 是否已经运行。实现**不启动/重置远端处理器，不重刷任何分区**；链路或服务不可用就报告并退出。
- AP_ENABLE、CURRENT、VBUS_ENABLE 的 GET 是否在这台设备的 ADSP 固件上提供有效回复。公开 HAL 对它们只展示 SET；本实现将其 GET 作为保存/恢复的严格门槛，不支持就拒绝开始实验。不能把这项额外能力描述成原厂源码已证。
- USB_VOLT_NOW 的单位由源码确认是 µV，但 source 模式是否测量到座子上的实际输出，仍需真机核对。4.4–5.5 V 是实现的验收策略。
- 原 PmicGlinkDxe 如果已经占用相同 channel，新通道打开可能失败；驱动不会强拆或改写原协议回调。
- USB_CONFIG 的 host 切换在真机上是否成功、U 盘是否能枚举、Windows 是否能继续启动。

**ExitBootServices 边界**：BeforeExitBootServices 中有一次 best-effort 关电，保留 host 数据角色给 OS；GLINK 自身会分配/释放内存，可能使 MapKey 过期，需要 loader 重新取 map。此 Mu 事件只发一次，失败不能指望第二次 EBS 再触发，也不能阻止 OS 继续。它不等于已验证的硬件断电保证。没有 OS 电源驱动时，关 VBUS 也会影响 EBS 后继续读 USB，这部分仍需 Windows PE 实测。

## 5. 构建与临时启动

```bash
python3 tools/build_acpi.py --check
python3 -m unittest discover -s tests -v
python3 tools/verify_overlay.py
./scripts/build.sh RELEASE
python3 tools/check_image.py --img dist/Mu-pista.img

# 只临时启动，不刷写、不切槽
/usr/bin/fastboot boot /home/Water500t/windows/pista-realme-gt7pro-uefi/dist/Mu-pista.img
```

产物：[Mu-pista.img](../dist/Mu-pista.img)。本轮前的镜像与应用基线保存在忽略目录 [otg-baseline-20261130](../out/otg-baseline-20261130)。基础镜像没有重新打包原机 Android 内核载荷，不用它替换已经安装的 96 MiB 双启动镜像。

手机临时启动后拔掉电脑线，接普通无外部供电的 OTG 转接与低功耗 U 盘，音量上进菜单，选 Windows。500 mA 初测不以移动硬盘为验收负载。

关键屏幕信息：

```text
PistaOtg: opening ADSP charger (PMIC source=0)
PistaOtg: waiting for OTG source attachment (ADSP notification 0x50)
PistaOtg: VBUS=... mV, limit=500 mA; starting host
PistaAcpi: boot: ... (USB=1)
PistaOtg: PMIC boost OFF (read back)
```

如果看到 `ADSP link unavailable`、属性超时、`source attachment not confirmed`、有 ACK 但 VBUS 未到位，记录完整提示与 `op/prop`，继续定位对应层；不要退回未知寄存器/GPIO试写。验收仍须真机确认 VBUS、卷与文件可读，随后确认退出回到菜单及原机系统行为。
