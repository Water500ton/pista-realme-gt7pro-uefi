# 06 · 卡在 "已进入 fastboot" 的排查

现象：执行 `fastboot boot dist/Mu-pista.img` 后，手机停在 **已进入 fastboot** 界面，
或者短暂重启后又落回 fastboot。

这只有三种可能，先用一个 10 分钟的对照实验分开：

## 对照实验：用原厂 boot.img 试 `fastboot boot`

```bash
fastboot boot dist/stock/boot.img     # 原厂 boot，96 MB，会慢一点
```

| 结果 | 结论 | 去哪 |
|---|---|---|
| 原厂也停在 fastboot/直接回来 | **`fastboot boot` 在你的 ABL 上不可用**（OPLUS 常见） | 走 A |
| 原厂能正常进 Android | ABL 接受临时启动，问题在我们的镜像 | 走 B |
| 原厂也黑屏/重启循环 | 设备/数据线/USB 口问题 | 换线换口，确认 `fastboot devices` |

---

## A · `fastboot boot` 不可用 → 改为刷 boot 分区

OPPO/realme 的 ABL 对 `fastboot boot` 支持很窄，很多机器只有 `flash` 路径可用。

```bash
# 1) 先确认能刷回原厂（这一步必须成功）
fastboot flash boot dist/stock/boot.img
fastboot reboot
#    能正常进系统 → 继续

# 2) 刷入我们的 UEFI
./scripts/flash.sh flash dist/Mu-pista.img
#    或手动：
fastboot flash boot dist/Mu-pista.img
fastboot reboot

# 3) 看结果
#    出 UEFI 画面   → 成功，继续 L3 测试
#    又回 fastboot  → 走 B（说明镜像/启动链有问题）
```

> 刷写前确保 `dist/stock/boot.img` 就在手边。落盘后回滚只需：
> `fastboot flash boot dist/stock/boot.img`

---

## B · ABL 接受启动但 UEFI 起不来

按可能性从高到低依次试，每次只改一个变量：

### B1. 内核压缩格式（先试这个）

pista 原厂 boot 的内核是**未压缩**的 arm64 Image（文件头 `MZ`），而 Mu 默认把
BootShim 用 **gzip** 压过再塞进 boot.img。如果这台机器的 ABL 不做内核解压，
跳进 gzip 流就会立刻崩，然后回落 fastboot。

已预编译好变体：

```bash
fastboot boot dist/alt/Mu-pista-nogzip.img     # 或 flash，见 A
```

它和主镜像唯一的区别是 `kernel_compression = "none"`，kernel 段是裸的
`BootShim + FD`（4.7 MB，`0x38` 处有 `ARM\x64`）。

### B2. 去掉 arm64 Image 头

有些 ABL 会按 `text_offset` 把内核搬到指定地址；BootShim 把 `text_offset`
写成了 `FD_BASE = 0xa7100000`，个别 ABL 会因此拒绝或搬错。

```bash
fastboot boot dist/alt/Mu-pista-nohdr.img
```

对应 `requires_kernel_header = false`（`0x38` 处不再是 `ARM\x64`）。

### B3. 抓崩溃现场

失败后回到 Android（或刷回原厂 boot 后）：

```bash
./scripts/collect_logs.sh
```

看 `pstore.txt` / `last_kmsg.txt`：

- 有 `PIL` / `subsys` 报错 → 卡在 `PILDxe` / `TzDxe`，先关掉 `SPSSDxe/PILDxe` 试；
- 完全空 → UEFI 在 SEC/PEI 就挂了，重点查 `FD_BASE` 与栈；
- 有 `XBL` 的 "boot fail" 记录 → ABL 侧启动失败，见 C。

### B4. 二分驱动

```bash
# 编辑 overlay/.../Include/DXE.inc，把末尾 Oplus* 组整组注释
python3 tools/verify_overlay.py && ./scripts/build.sh RELEASE
```

首版只需要：DxeCore、GIC/Timer、UFS、显示、按键、BDS。其余全部可以后加。

---

## C · pvmfw / OPLUS 校验（最后考虑）

pista 的启动链里有 `pvmfw.img`（264 KB）和 `oplus_sec`、`oplusstanvbk`。
SM8750 上主 VM 可能跑在 Gunyah 下，boot 镜像要经过 pvmfw/oplus 校验；
解锁只关掉 AVB，不一定关掉这一层。

如果 B1/B2 都不行，且刷**原厂 boot** 一切正常，基本可以判定是这一层在拦。
可选方向：

1. **合体 BOOT**（推荐）：不动 boot，把 UEFI 附加在原厂内核之后，
   由原厂内核入口先跑一个选择器再跳 UEFI——SunUEFI 在小米平板上就是这么绕过
   pvmfw 限制的。代价是要改一版内核/引导器，工作量大但最稳。
2. **确认 `fastboot getvar unlocked`**：如果是 `no` 或 `unlocked-critical` 之外的
   状态，先解决解锁。
3. 不要动 `xbl/abl/pvmfw` 分区——那是变砖路径。

---

## 记录模板

把下面几行填了发我，就能定位：

```
1. fastboot boot 的输出：      （贴 OKAY/FAILED 原文）
2. 原厂 boot.img 做对照的结果： 进系统 / 停在 fastboot / 黑屏
3. 屏幕现象：                 已进入fastboot / 亮屏无内容 / 花屏 / 重启循环
4. fastboot devices 在失败后：  仍在 / 消失几秒又回来
5. collect_logs.sh 的 pstore.txt 前 50 行
```

---

## "卡第一屏"怎么区分

realme 开机到 fastboot 是两层画面，含义完全不同：

| 画面 | 含义 | 处理 |
|---|---|---|
| 黑底白字 **"已进入 fastboot"**（还没到绿色 START） | bootloader 正在切 fastboot，通常只是慢/按键没按住 | 长按电源 10–15 s 强制重启；再 **音量下 + 电源**，等 5–10 s 让绿色菜单出来 |
| **绿色 START 的图形菜单** | 已在 ABL fastboot，没执行我们的镜像 | 走本文 A（flash）或 B |
| **realme / OPPO 开机 logo**（第一屏） | ABL 接受了镜像并跳转，但 UEFI 没出画面/卡死 | 先刷回原厂；这是"有进展"，按 B1→B2→显示变体→最小集 依次试 |

判定小技巧：卡住时在电脑上执行

```bash
lsusb            # Linux
# 或 Windows 设备管理器
```

- 看到 `Qualcomm ... fastboot` → 还在 bootloader；
- 看到新出现的非 fastboot 设备（如 "UEFI" / 未知设备）→ **UEFI 已经跑起来，只是没显示**；
- 什么都没出现 → 设备已挂死/断电。

## 变体镜像一览

| 文件 | 改了什么 | 什么时候用 |
|---|---|---|
| `dist/Mu-pista.img` | 默认：gzip 内核 + ARM 头 | 基准 |
| `dist/alt/Mu-pista-nogzip.img` | `kernel_compression = "none"` | 怀疑 ABL 不解压 gzip（原厂内核就是未压缩 Image） |
| `dist/alt/Mu-pista-nohdr.img` | `requires_kernel_header = false` | 怀疑 ABL 按 `text_offset=0xa7100000` 搬内核 |
| `dist/alt/Mu-pista-display.img` | `USE_CUSTOM_DISPLAY_DRIVER = 1` | **UEFI 在跑但黑屏/停在 logo**，用 CPRDxe + AB849 面板 XML 自己点亮 |
| `dist/min/Mu-pista-min.img` | 最小 DXE 集（去掉 OPLUS/USB/PIL/充电等） | 怀疑某个驱动挂死，先确认能不能出画面 |

推荐顺序（都走 flash，每次失败先刷回原厂 boot）：

| 现象 | 先试 |
|---|---|
| 卡 logo，**USB 完全不枚举**（lsusb 里没有手机） | `nogzip` → `min` → `nohdr` → `display` |
| 卡 logo，但 USB 出现新设备 | `display` → `min` |
| 回 fastboot 菜单 | `nogzip` → `nohdr` → `display` |

```bash
fastboot flash boot_a dist/alt/Mu-pista-nogzip.img
fastboot reboot
```

> "USB 完全不枚举 + 卡 logo" 说明 UEFI 连 USB 初始化都没跑到，是**早期卡死**，
> 不是"只是没显示"。首猜 ABL 不解压 gzip（原厂 boot 的内核就是未压缩 Image）。

---

## 决定性实验：ABL 到底有没有执行我们的 kernel？

`xbl_config.img` 里藏着 pista 的 UEFI 内存图（`qcom,uefimem` DT），解出来和 dodge 的
`MemoryMapLib` **完全一致**：

```
UEFI_FD        0xA7000000 0x400000     UEFI_Stack   0xA760D000 0x40000
UEFI_FD_Resv   0xA7400000 0x200000     Info_Blk     0xA7601000 0x1000
Display_Resv   0xFC800000 0x2B00000    Log_Buffer   0xA7605000 0x8000
```

也就是说 FD 基址、栈、信息块都没错。剩下的唯一问题是：ABL 有没有跳进我们的镜像。

用一个 8 KB 的"内核"来回答——它不做任何 UEFI 的事，只把帧缓冲刷成品红然后死循环：

```bash
fastboot flash boot_a dist/test/fbtest-magenta.img
fastboot reboot
```

| 结果 | 结论 |
|---|---|
| **屏幕变品红**（可能只闪一下然后看门狗重启） | ABL 确实执行了我们的 kernel → 问题在 Mu UEFI 内部，继续缩 DXE / 查 SEC |
| 屏幕完全不变 / 直接回 fastboot | ABL 没跳进来 → pvmfw/签名/格式问题，需要走"合体 BOOT" |
| 花屏或其它颜色 | 也说明执行了，只是帧缓冲格式/地址不同 |

原理：`fbtest.S` 只写 `0xFC800000`（`Display_Reserved`，Mu 的 `SimpleFbDxe` 用的同一个地址），
不依赖任何 UEFI 代码，所以能干净地区分"ABL 拒绝"和"UEFI 崩溃"。

测完回滚：`fastboot flash boot_a dist/stock/boot.img`。

---

## 品红实验结论（已验证）

`fbtest-magenta.img` 刷入后**屏幕变品红** → ABL 确实把控制权交给了我们的镜像。
问题不在 ABL 签名/pvmfw，而在 BootShim → Mu 的交接阶段。

对比三个镜像的差异，锁定在 arm64 Image 头的 `text_offset`：

| 镜像 | text_offset | 内核压缩 | 结果 |
|---|---|---|---|
| `fbtest-magenta.img` | `0x0` | 无 | **执行了**（屏幕变品红） |
| `Mu-pista-nogzip.img` | `0xA7100000` | 无 | 直接 fastboot |
| `Mu-pista.img` | `0xA7100000` | gzip | 卡 logo |

pista 的 UEFI FD 在 `0xA7000000`（4 MB），而 BootShim 的 Image 头把 `text_offset`
写成了 `FD_BASE = 0xA7100000`。如果 ABL 按这个值把镜像搬过去，就等于**覆盖正在运行的
ABL 自身代码**，跳转前就把 bootloader 弄坏了 → 回落 fastboot。

## 修正变体

`dist/alt/Mu-pista-toff0.img`：保留 `ARM\x64` 头（ABL 能识别），但
`text_offset = 0`，内核不压缩。

```bash
fastboot flash boot_a dist/alt/Mu-pista-toff0.img
fastboot reboot
```

备选：`dist/alt/Mu-pista-nohdr-nogzip.img`（完全去掉 Image 头 + 不压缩）。

如果 toff0 能出画面，构建规则就固定为：

- `kernel_compression = "none"`
- `BootShim.S` 里 `_StackBase: .quad 0`（而不是 `FD_BASE`）

---

## 面包屑调试：卡在 SEC 哪一步

`dist/test/bc1-stages.img` 在 SEC 的各阶段把整屏刷成不同颜色（后一个覆盖前一个），
**最后看到的颜色 = 最后成功走到的阶段**：

| 颜色 | 阶段 | 含义 |
|---|---|---|
| 绿 `#00FF00` | SEC 模块入口 | 已进入 Mu，卡在 `PlatformInitialize` |
| 红 `#FF0000` | `PlatformInitialize` 返回 | 卡在串口/`InitializeMemory` |
| 黄 `#FFFF00` | 内存/HOB 就绪 | 卡在 `PlatformPeim` 或 FV 解压 |
| 青 `#00FFFF` | FV 解压完成 | 卡在加载 DxeCore |
| 蓝 `#0000FF` | DxeCore 已加载 | 卡在 DXE 早期 |
| 仍 logo | 没进 SEC | 卡在 BootShim 拷贝/跳转 |

```bash
fastboot flash boot_a dist/test/bc1-stages.img
fastboot reboot
```

注意颜色可能一闪而过，最后屏幕停在哪个颜色就是哪个阶段。

---

## 橙色之后：DXE 二分

橙色（`DxeMain` 入口）说明 SEC/PEI/内存/FV 都正常，问题在 DXE 阶段。
同时确认了内存图错误：pista 的 `DXE_Heap` 是 `0xBE360000`（dodge 是 `0xB90C0000`，
正好落在 pista 的 `DBI_Dump` 里），已在 `overlay/.../MemoryMapLib.c` 修正。

| 镜像 | 内容 | 判定 |
|---|---|---|
| `dist/min/core.img` | 只保留 EDK2 核心 + SimpleFb + 控制台 + BDS，无任何 Qcom 驱动 | 出画面 → 核心没问题，凶手在 Qcom 驱动里 |
| `dist/min/min2.img` | core + 必备 Qcom 驱动（DALSys/Pmic/UFS/Buttons…） | 出画面 → 凶手在 OPLUS/USB/PIL 组 |
| `dist/test/bc2-mapfix.img` | 全量驱动 + 橙色面包屑 | 复现用 |

两个镜像都基于：`text_offset = 0`、`kernel_compression = "none"`、修正后的内存图。
