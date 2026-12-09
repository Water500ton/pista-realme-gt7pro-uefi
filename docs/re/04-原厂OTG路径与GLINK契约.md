# 04 · 原厂 OTG 路径与 GLINK 契约（pista / RMX5010）

> 研究日期：2026-11-30。方法：先读本机源码、补丁及完整原厂 DTS，再读 realme 官方公开的 GT7 Pro Android V / B 内核源码。未操作设备，未修改参考源码；本报告不构成新的真机验证记录。

## 1. 核心结论与撤回的推断

**本机 pista 原厂 DT 的 `qcom,otg_boost_src = <0>`，在两版官方 HAL 中都表示 `OTG_BOOST_SOURCE_PMIC`，不是 `EXTERNAL`。原厂 AP 的正常供电入口是向 ADSP `charger_pd` 发送 GLINK 属性消息。**

需要纠正前面的交接与逆向报告：

- `SetVbusEn` 最终落到 PmicDxe 空桩，可以证明**那一条 UEFI 协议调用没有执行供电动作**。它不能证明整机还需要 AP 直接写某个 PMIC `OTG_EN`、不能定位充电 IC，也不能排除 ADSP GLINK 供电入口。
- “OVP GPIO → booster GPIO → 未知 PMIC OTG_EN → VBUS FET”是旧推断，不是已经查明的 pista 硬件序列。**不得据此新增臆测的 PMIC/I²C 寄存器写。**
- AP 直接拉 OVP/booster 的代码确实存在，但仅用于 `otg_boost_src == EXTERNAL`（枚举值 **1**）。pista 的当前配置是 **0**，正常 `OTG_BOOST_ENABLE` 调用会绕开该 GPIO 分支。
- 在所核对的原厂 HAL 中，外置分支开启是 **OVP 高 → booster 高**，关闭是 **booster 低 → OVP 低**，两步间**没有显式 10 ms 延时**。不要把其他平台的延时移植成 pista 的硬件要求。
- 公共内核公开的是 AP 到 ADSP 的契约；`charger_pd` 内部究竟写哪个 PMIC/外部 IC、寄存器地址和内部延时，没有在这些公开内核入口中给出。其执行细节在本研究的闭源固件边界之外。

证据：[V 版 boost 实现][v-boost]、[V 版枚举][v-source-enum]、[B 版 boost 实现][b-boost]、[B 版枚举][b-source-enum]。

## 2. 来源、版本与板级匹配

| 来源 | 固定版本 | 用途 |
| --- | --- | --- |
| 本机完整原厂 [pista.dts](../../overlay/Resources/DTBs/pista.dts#L24923) | 当前工程携带的完整设备树 | 实际板级配置；不要假设整个 DT 与某一个公开源码快照完全相同 |
| realme [Android V vendor 发布][v-repo] | `f48e376e6870e123aa2208d3718a4fd97f60f845`，提交说明 `RMX5010_15.0.0.181(CN01)` | 主证据，含 `oplus_hal_adsp`、MMS、virtual buck、24600 板级 DTS |
| realme [Android B vendor 发布][b-repo] | `75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362`，提交说明 `RMX5010_16.0.0.211(CN01)` | 交叉核对；新增 `soccp_support` / OEM 属性路径 |
| realme [Android V kernel 发布][v-kernel] | `83f54042c32cee469c4e240264d29742fb73da65` | `pmic_glink_hdr` 的正式定义 |
| 本机 Linux [0007 补丁](../../../pista-realme-gt7pro-linux/patches/0007-power-supply-qcom_battmgr-add-realme-pista-gauge-and-pd18w.patch#L450) | 当前 sibling 工程 | 本地工程经 GLINK 请求 OTG 的实现旁证；不是原厂 AP GPIO 时序证据 |

官方板级 overlay 明确选择 `pista-24600`，并 include [24600 充电配置][v-overlay]；充电节点 `compatible = "oplus,hal_sm8350"`，对应 [HAL 的 match table][v-match]。名字中的 `sm8350` 是共享驱动名称，不能由此认为它不是 SM8750 使用的文件。构建连接见 [v2 Makefile 第 98 行][v-make]。

本机完整原厂 DTS 中可直接核对：

- [24923 行](../../overlay/Resources/DTBs/pista.dts#L24923)：GLINK channel 为 `PMIC_RTR_ADSP_APPS`，subsystem 为 `lpass`，保护域为 `msm/adsp/charger_pd`。
- [24935 行](../../overlay/Resources/DTBs/pista.dts#L24935)：`oplus,otg_scheme = <0>`，官方 [24600 配置第 512 行][v-board-scheme] 注明 `0:cid 1:ccdetect_gpio 2:switch`。
- [24947 行](../../overlay/Resources/DTBs/pista.dts#L24947)：OVP 为 PMIH010X SID7 GPIO11；booster 为 PM8550VE SID8 GPIO8。
- [24953 行](../../overlay/Resources/DTBs/pista.dts#L24953)：`qcom,otg_boost_src = <0>`；[24958 行](../../overlay/Resources/DTBs/pista.dts#L24958) 为 `oplus,hal_sm8350`。
- 本机完整 DTS 未出现 `oplus,soccp_support`。B 版 HAL 的这个开关由 [5348 行][b-soccp] 的 `of_property_read_bool()` 决定；不能仅因 Android 大版本较新就选择 OEM 命名空间。

公开 V/B 的已核对 24600 与公共 overlay 片段中没有发现对 `soccp_support` 的设置，也没有在这些片段中找到本机完整 DTS 的 `qcom,otg_boost_src` 属性来源。因此本文以**本机完整原厂 DT 的显式 0**作为当前板级选择依据，不把不完整片段的缺省值代入。V 版 [4749 行][v-parse] 在读不到该属性时默认 EXTERNAL，与“本机显式 0”是不同情况。

参考下载位于工作区独立资料目录 [otg-source-research-20261130](../../../otg-source-research-20261130)，保持原目录层级；它不是固件源树的一部分。

## 3. 原厂正常调用链

### 3.1 初始化 AP 的 OTG 通知/控制入口

原厂 [probe][v-probe] 的相关部分：

```text
battery_chg_probe
  → pmic_glink_register_client(owner=0x800A, name="battery_charger")
  → battery_chg_notify_enable()
  → schedule otg_init_work(0)
      → oplus_otg_init_status_func()
          → oplus_otg_ap_enable(true)
              → USB_OTG_AP_ENABLE = 1
              → GET USB_CID_STATUS
              → CID != 0 时：oplus_ccdetect_enable()
                  → GET USB_TYPEC_MODE
                  → SET USB_TYPEC_MODE = QCOM_TYPEC_PORT_ROLE_DRP (0)
                  → GET USB_TYPEC_MODE
```

定位：[注册 client 第 10933 行][v-register]；[probe 第 11009 行][v-probe]；[AP enable / CID / DRP 第 1439 行起][v-ap-init]。ADSP 崩溃恢复也会在 [2160 行][v-recover] 延后 500 ms 重新执行 `otg_init_work`，这 500 ms 是恢复调度延时，不是 booster 上电时序。

`USB_OTG_SWITCH` 是另外一个设置入口：[oplus_chg_8350_set_otg_switch_status 第 7317 行][v-switch] 只发送对应属性的 `en`。它不是 `USB_OTG_AP_ENABLE` 的别名，也不直接证明远端如何设置 CC 寄存器。若 UEFI 要复现原厂 AP 初始化，不能只发 SWITCH 而漏掉 AP_ENABLE。

### 3.2 附件接入到供电开启

```text
ADSP charger_pd
  → GLINK 通知：opcode 0x07, notification BC_OTG_ENABLE (0x50)
  → handle_notification(): otg_online = true; 触发 OPLUS_IC_VIRQ_OTG_ENABLE
  → oplus_wired_otg_enable_handler()
  → oplus_wired_otg_enable_handler_work()
      → GET_OTG_ENABLE（HAL 返回缓存的 otg_online）
      → 设置 OTG 电流上限
      → 设置 OTG 电压 5000 mV（此 HAL 的 setter 实际是空实现）
      → OPLUS_IC_FUNC_OTG_BOOST_ENABLE(true)
  → virtual buck: oplus_chg_vb_otg_boost_enable()
  → oplus_chg_8350_otg_boost_enable()
      → 若 src == EXTERNAL(1)：OVP GPIO → booster GPIO
      → 否则（pista src == PMIC(0)）：
          write_property_id(USB, USB_OTG_VBUS_REGULATOR_ENABLE, 1)
          → battery_chg_write()
          → pmic_glink_write()
          → ADSP charger_pd 执行硬件操作并应答
```

精确入口：

- [HAL 通知 2858 行][v-notify]：`BC_OTG_ENABLE` / `BC_OTG_DISABLE` 更新 `otg_online` 并触发 VIRQ。
- [MMS handler 4253 行][v-virq]：普通情况立即安排 work；只有无线充互斥且无线充尚未初始化才延后 1000 ms。
- [MMS work 3202 行][v-mms]：限流、电压、boost 开关调用顺序；[HAL 7474 行][v-get-otg] 的 GET_OTG_ENABLE 仅返回 `otg_online`，不是一次硬件 VBUS 电压测量。
- [virtual buck 1737 行][v-vbuck]：将调用转发到板级配置列出的 child IC；[24600 第 73 行][v-board-buck] 选择 `oplus_pm8550_charger`。
- [HAL 6738 行][v-boost]：PMIC 分支只有 GLINK 写，不调用 OVP/booster GPIO，也没有第三步直接 PMIC `OTG_EN` 写。

[MMS work 第 3266 行][v-mms] 还先尝试 `OPLUS_IC_FUNC_DISABLE_VBUS(true,false)`，但允许 `-ENOTSUPP`；当前 `oplus_hal_adsp` 的 function switch 未提供这个方法。它不能据名字推断为 pista 上另一个必须直接操作的 FET。

### 3.3 限流与电压

- 官方 [24600 DTS 第 71 行][v-board-limit] 规定 `usbtemp_otg_cc_boot_current_limit = <1250>`，单位 mA。
- [HAL 第 6780 行][v-limit] 发送 `USB_OTG_BOOST_CURRENT = curr_ma`；对于 silicon 电池且 SOC ≤ 1%，会改为 500 mA。
- [HAL 第 6773 行][v-voltage] 的 `set_otg_boost_vol()` 只 `return 0`。MMS 的 5000 mV 调用不能当作“已经通过寄存器把输出设为 5 V”的证据。
- [HAL 第 6712 行][v-input-vol] 的 `get_input_vol()` 读取 `USB_VOLT_NOW`（USB property **1**），再除以 1000 向上层返回 mV，证明远端消息的原始单位是 **µV**。这个函数描述的是输入电压；公开代码没有证明该读数在 OTG **source** 状态一定反映 Type-C 插座输出。用 4.4–5.5 V 作验收窗口是固件自己的工程策略，仍需 source 状态真机验证。
- 固定使用 **500 mA** 是可说明的 bring-up 策略；它在原厂代码里对应 silicon 电池极低 SOC 的限流值，不是 24600 正常工作的默认限流。
- 本机 Linux 补丁采用 1500 mA，并在 [README 第 20 行](../../../pista-realme-gt7pro-linux/README.md#L20) 声称真机验证了 5.1 V / 1.5 A。这是本地项目的验证记录；它不同于公开原厂板级配置的 1250 mA 默认值，本报告未重复硬件测试。

## 4. USB 与 OEM 属性命名空间：严禁混用

所有数值均按 `OPLUS_FEATURE_CHG_BASIC` 启用后的枚举计算。

| 动作 | USB 属性 ID；SET=0x33 / GET=0x32 | OEM 属性 ID；SET=0x300 / GET=0x301 |
| --- | --- | --- |
| AP OTG enable | `USB_OTG_AP_ENABLE = 0x11` | `OPLUS_USB_OTG_AP_ENABLE = 0x0c` |
| OTG switch | `USB_OTG_SWITCH = 0x12` | `OPLUS_USB_OTG_SWITCH = 0x0d` |
| CC orientation（读取） | `0x14` | `0x0f` |
| CID status（读取） | `0x15` | `0x10` |
| Type-C mode | `USB_TYPEC_MODE = 0x16` | `OPLUS_USB_TYPEC_MODE = 0x11` |
| VBUS regulator enable | `USB_OTG_VBUS_REGULATOR_ENABLE = 0x18` | `OPLUS_USB_OTG_VBUS_REGULATOR_ENABLE = 0x13` |
| OTG current limit（mA） | `USB_OTG_BOOST_CURRENT = 0x40` | `OPLUS_USB_OTG_BOOST_CURRENT = 0x3b` |

USB 来源：[V 版 enum usb_property_id 第 280 行][v-usb-enum]；opcode 来源：[V 版头文件第 54 行][v-msg-def]。OEM 来源：[B 版 oplus_pmic_glink_id.h 第 4 行起][b-oem-enum]，其中枚举从 `OPLUS_PROPERTY_SET_ICL = 0` 连续递增。

B 版同时保留两套属性；[8062 行][b-boost] 根据 `soccp_support` 选择 `oplus_psy` 或 USB psy；[8130 行][b-limit] 对限流做相同选择；[13653 行][b-opcode] 定义 OEM psy 的 GET/SET opcode。**OEM `0x13` 与 USB `0x18` 才对应同一个逻辑开关。把 OEM 的 `0x3b` 配上 USB opcode `0x33` 会发送另一个 USB 属性，不能用。**

本机 Linux [0007 补丁第 450 行](../../../pista-realme-gt7pro-linux/patches/0007-power-supply-qcom_battmgr-add-realme-pista-gauge-and-pd18w.patch#L450) 优先发 OEM boost，并有 USB boost fallback；它的 OEM 限流 ID 与 B 版公开枚举吻合，但没有提供 USB 限流 fallback。该补丁的“能供电”记录不能单独证明 USB/OEM 两条链都已真机验证。

**GET 的证据也要逐属性区分。** 原厂 HAL 展示了 SWITCH、TYPEC_MODE、CID、VOLT_NOW 等属性的 GET；所核对的正常 OTG 入口只对 AP_ENABLE、VBUS_REGULATOR_ENABLE、BOOST_CURRENT 做 SET，没有展示相应 GET。固件可以把这些 GET 作为要求状态可恢复的附加门槛，并在不支持时安全拒绝；但在实测前不能宣称它们已由原厂公开调用链证明可读。SET 返回 ACK 本身也不能独立证明 GET 接口存在。

## 5. GLINK 消息的确切布局和 ACK

### 5.1 SET / GET

正式 [pmic_glink_hdr 第 44 行][v-hdr] 包含三个 `u32`：`owner`、`type`、`opcode`，共 **12 B**。本机 ARM64 为小端。

原厂 [请求/响应结构第 438 行][v-msg-layout]：

```c
/* 请求：24 B */
struct Request {
  uint32_t owner;        /* 0x800A = 32778 */
  uint32_t type;         /* 1 = REQ_RESP */
  uint32_t opcode;       /* USB SET 0x33 / GET 0x32；或选定的 OEM opcode */
  uint32_t battery_id;   /* 0 */
  uint32_t property_id;
  uint32_t value;        /* GET 时为 0；SET 时为值 */
};

/* 响应：24 B；注意没有 battery_id，字段偏移不同 */
struct Response {
  uint32_t owner;
  uint32_t type;
  uint32_t opcode;
  uint32_t property_id;
  uint32_t value;
  uint32_t ret_code;     /* 0 成功 */
};
```

[write_property_id 第 1037 行][v-property] 完整组包；[battery_chg_write 第 1000 行][v-write] 调 `pmic_glink_write()` 后等待 completion，超时常量在 [头文件第 117 行][v-wait] 为 **2500 ms**。

响应校验见 [validate_message 第 2572 行][v-ack]：必须 `len == sizeof(Response)` 且 `ret_code == 0`；[handle_message 第 2643 行][v-ack-set] 对 USB/BAT/WLS SET 只有通过校验才完成 ACK。固件实现还应匹配 owner/opcode/property，避免把异步消息或另一个请求的应答当成此次成功。

**传输层“发送成功”不等于远端执行成功，也不等于实际输出 5 V。** 原厂 `battery_chg_write()` 在 GLINK DOWN 时甚至直接 `return 0`（[1010 行][v-write]），这是内核缓存策略，不应照搬为 UEFI 硬件验收。UEFI 应要求有效应答，并把 VBUS 检测与 USB 枚举作为另外的硬件判据。

### 5.2 通知订阅与异步消息

[通知结构第 425 行][v-msg-layout] 与 [battery_chg_notify_enable 第 1088 行][v-subscribe]：

```text
通知订阅请求：28 B
  hdr = {owner=0x800A, type=2, opcode=0x04}
  battery_id=0, power_state=0, low_capacity=0, high_capacity=0

异步通知：16 B
  hdr = {owner=0x800A, type=2, opcode=0x07}
  notification = 0x50（OTG_ENABLE）或 0x51（OTG_DISABLE）等
```

异步通知 `0x50` 是接入/供电请求状态，不是电压已达到 5 V 的证明。`0x51` 在原厂 AP 路径会引发下一节所述的关闭。

**订阅 ACK 的布局不要套用属性 ACK。** 原厂 [handle_message 第 2650 行][v-subscribe-ack] 对 `BC_SET_NOTIFY_REQ` 直接 `ack_set=true`，没有要求它必须是上述 24 B 的 property response；公开代码由此不能证明订阅应答 payload 的固定长度。应识别匹配的 owner/type/opcode，在了解实际布局前不要访问不存在的 property/ret_code 字段。

## 6. 开启、关闭与失败清理契约

### 6.1 从原厂源码能直接得到的开启条件与步骤

1. GLINK 通道及 ADSP `charger_pd` 必须可用。公开 DT 指明目标服务，但**加载一个 UEFI GLINK DXE 本身是否足以让远端服务运行**不属于本报告已证事实。
2. 复现原厂初始化：通知订阅；`AP_ENABLE=1`；读取 CID，原厂在 CID 非零时将 Type-C mode 设置为 DRP=0 并回读。
3. 若本入口需要打开 OTG 检测开关，通过对应命名空间写 `SWITCH=1`。这是原厂存在的 setter；其远端 CC 配置细节未公开。
4. 在确认附件/供电角色并准备供电时，先设限流（原厂 24600 默认 1250 mA），再 `VBUS_REGULATOR_ENABLE=1`，每次均等待并校验 ACK。
5. 读取/确认 VBUS 和 USB 枚举，分别报告“GLINK 请求成功”“VBUS 到位”“USB 卷出现”。现有 UEFI `SetVbusEn` 空桩的返回值不能代替其中任何一项。

原厂的接入驱动是 CID/CC/ADSP 通知，不是本地 Linux 补丁使用的 xHCI `USB_BUS_ADD`。UEFI 的 host 控制器启动/数据角色也属于独立阶段；本报告没有证明现有 UsbConfigDxe 的 `StartController()` 在平台短路情况下能正确切换角色。

### 6.2 原厂关闭

正常拔出路径：[通知处理第 2867 行][v-notify-off] 将 `otg_online=false`，触发同一 VIRQ；[MMS work 第 3280 行][v-mms] 最终调用 `OTG_BOOST_ENABLE(false)`；[HAL 第 6763 行][v-boost] 写 **同一命名空间的 VBUS regulator property = 0**。关闭不先把 current limit 写 0，也不靠拉低 EXTERNAL GPIO 来替代 PMIC 分支的关闭。

原厂 [shutdown 第 11080 行][v-shutdown] 也会把 `otg_online` 清零并触发 VIRQ。其 `oplus_typec_disable()` 函数名与注释容易误导：实际 [1112 行][v-typec-disable] 发送的是 **TYPEC_MODE = DRP (0)**，不是枚举 DISABLE (3)。不要只根据函数名给 UEFI 写错误值。

### 6.3 UEFI 清理建议（工程契约，与原厂源码事实分开）

- 任何本入口已经请求或可能请求成功的供电，在返回菜单、启动失败或卸载前，都应发送 **VBUS_ENABLE=0** 并验证 ACK。若开始请求超时，仍要尝试关闭，因为远端可能已经执行而应答丢失。
- 关闭 ACK 未确认时应保留“关闭未确认”状态；不能因把本地布尔变量清零就显示已经关电。
- SWITCH、TYPEC_MODE 的初值应先读取，退出时恢复本入口改变过的状态。原厂正常拔出只发 boost off，不足以证明每次都必须 `AP_ENABLE=0` 或 `SWITCH=0`；那些恢复动作需根据固件自己的状态所有权决定。
- 若需要 `ExitBootServices` 阶段清理，须在 Boot Services 与 GLINK 传输仍可用时完成；报告未验证事件回调内传输、TPL、等待 ACK 及远端继续运行条件。不要在高 TPL 中盲目执行阻塞 GLINK 调用。
- Windows 接管后若没有对应电源驱动，关电与继续从 USB 读取的矛盾仍需单独设计。源码证据本身不能证明任何交接策略已经可用。

## 7. GPIO 分支的精确范围与尚未知的寄存器

仅对于 `EXTERNAL=1`，原厂 [6738 行][v-boost] 的开启顺序为 OVP→booster，关闭反序；异步辅助 [2227 行][v-external-work] 同样有 `src == EXTERNAL` 条件。GPIO helpers [1597 行起][v-gpio] 用 `gpio_direction_output()` 加 pinctrl state，初始化先选各自 sleep state。

[24600 pinctrl 第 905 行][v-pinctrl] 对 booster GPIO8 与 OVP GPIO11 均规定：`function="normal"`、`bias-disable`、`power-source=0`、active 输出高 / sleep 输出低、`qcom,drive-strength=3`。此处的 `3` 是 Linux pinctrl 硬件强度配置，不自动等于 UEFI 私有协议的枚举值 `3`。

这些 helpers 与 EXTERNAL 调用分支之间没有显式 `msleep(10)` / `mdelay(10)`。原厂其他 50/55/500/800/1000 ms 的 work 调度或去抖延时不能当成 GPIO 间隔。

本研究**未获得**以下硬件事实：

- ADSP 内部所控制的实际 OTG boost 芯片/外设型号及完整供电拓扑；逻辑节点 `oplus,pm8550_charger` 不能独立证明物理 OTG converter 在 PM8550 内部。
- 一个已证明属于 pista 的 `OTG_EN` 寄存器地址、mask、SPMI SID 或外部 IC I²C 写序列。
- ADSP 在执行 VBUS enable 时是否还会控制同名 GPIO、其他 FET、限流电路或 CC mux，以及其内部延时。
- 无 ADSP 服务时仅拉两个 GPIO能否单独出 5 V。

因此，当前有证据的最小实现方向是**按正确命名空间复现 GLINK 契约并检测真实结果**；下一步的不确定性是 UEFI 阶段远端服务与数据角色的可用性。继续逆向 SPMI ABI 可以用于独立研究，但不能以旧交接的“必需 PMIC OTG_EN”推断作为写寄存器依据。

[v-input-vol]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L6712
[v-wait]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L117
[v-subscribe-ack]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2650
[v-repo]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/commit/f48e376e6870e123aa2208d3718a4fd97f60f845
[b-repo]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/commit/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362
[v-kernel]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-kernel-source/commit/83f54042c32cee469c4e240264d29742fb73da65
[v-overlay]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/kernel_platform/qcom/opensource/devicetree/oplus/pista-24600-sun-overlay.dts#L9
[v-board-scheme]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/kernel_platform/qcom/opensource/devicetree/oplus/oplus_chg/oplus-chg-24600.dtsi#L512
[v-board-limit]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/kernel_platform/qcom/opensource/devicetree/oplus/oplus_chg/oplus-chg-24600.dtsi#L71
[v-board-buck]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/kernel_platform/qcom/opensource/devicetree/oplus/oplus_chg/oplus-chg-24600.dtsi#L73
[v-pinctrl]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/kernel_platform/qcom/opensource/devicetree/oplus/oplus_chg/oplus-chg-24600.dtsi#L905
[v-match]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L11123
[v-make]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/Makefile#L98
[v-source-enum]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L399
[b-source-enum]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L425
[v-parse]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L4743
[b-soccp]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L5348
[v-boost]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L6738
[b-boost]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L8062
[v-ap-init]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1439
[v-register]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L10933
[v-probe]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L11009
[v-recover]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2160
[v-switch]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L7317
[v-notify]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2858
[v-notify-off]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2867
[v-virq]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/mms/oplus_mms_wired.c#L4253
[v-mms]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/mms/oplus_mms_wired.c#L3202
[v-get-otg]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L7474
[v-vbuck]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/hal/oplus_virtual_buck.c#L1737
[v-limit]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L6780
[b-limit]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L8130
[v-voltage]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L6773
[v-usb-enum]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L280
[b-oem-enum]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_pmic_glink_id.h#L4
[b-opcode]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidB-vendor-source/blob/75e40ad4b9c5f6d4378ed416ba4a88e5c2ba1362/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L13653
[v-msg-def]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L54
[v-hdr]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-kernel-source/blob/83f54042c32cee469c4e240264d29742fb73da65/include/linux/soc/qcom/qti_pmic_glink.h#L44
[v-msg-layout]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.h#L425
[v-property]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1037
[v-write]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1000
[v-ack]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2572
[v-ack-set]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2643
[v-subscribe]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1088
[v-shutdown]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L11080
[v-typec-disable]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1112
[v-external-work]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L2227
[v-gpio]: https://github.com/realme-kernel-opensource/realme_GT7pro-AndroidV-vendor-source/blob/f48e376e6870e123aa2208d3718a4fd97f60f845/vendor/oplus/kernel/charger/v2/charger_ic/oplus_hal_adsp.c#L1597
