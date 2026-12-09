# 16 · ADSP 分片已取齐，但当前 UEFI PIL 内存窗口不兼容

> 2026-12-01。用户从 rooted Android 提供了完整 ADSP 分片，并从全量 OTA 提取/交叉检查了分区。本文记录离线验证结论；没有修改 UEFI 内存地址，没有操作设备。

## 输入

设备目录：`/home/Water500t/windows/adsp-firmware/device-image/`

包含：

```text
adsp.mdt
adsp.b00 ... adsp.b54（设备实际编号存在合法空洞）
adsp_dtb.mdt
adsp_dtb.b00 ... adsp_dtb.b02
```

设备只读状态：

```text
3000000.remoteproc-adsp
state: running
firmware: adsp.mdt
```

`adsp.mdt` 和 `adsp_dtb.mdt` 与此前提供的 MDT 文件 SHA-256 一致。分片由设备真实 `/vendor/firmware_mnt/image` 拉取。

## 设备实测与完整分片（2026-12-01）

设备重新连接后只读确认：

```text
3000000.remoteproc-adsp
state: running
firmware: adsp.mdt
```

从 `/vendor/firmware_mnt/image` 拉取完整文件到：

```text
/home/Water500t/windows/adsp-firmware/device-image/
```

该目录包含 53 个 `adsp.bNN` 分片（设备编号存在合法空洞 `b25`）、3 个 `adsp_dtb.bNN` 分片及两个 MDT。MDT SHA-256 与此前用户提供的两个 MDT 一致。ADSP 分片总量约 40 MiB，DTB 分片总量 163,328 B。

全量 OTA `/home/Water500t/Downloads/17.0.112.zip` 的 `dsp` 分区只有 `/adsp` 动态模块，`vendor` EROFS 的 `firmware` 目录也没有主 ADSP MDT/分片；Android 的 `/vendor/firmware_mnt` 实际来自 modem 分区。设备实测文件是当前最可信的完整输入。


离线解析 ELF32 Qualcomm Hexagon MDT program headers：

```text
adsp:
  53 个 PT_LOAD
  PA 0x9f300000 .. 0xa4380000
  LOAD memory 总量约 0x507e359

adsp_dtb:
  1 个 PT_LOAD
  PA 0x9f280000 .. 0x9f2a6e34
```

校验脚本：[tools/validate_adsp.py](../tools/validate_adsp.py)：

```bash
python3 tools/validate_adsp.py /home/Water500t/windows/adsp-firmware/device-image
```

它确认 MDT/分片集合存在，并报告当前 PIL 内存窗口不兼容：

```text
ERROR: adsp PA range 0x9f300000..0xa4380000 escapes PIL window 0x89e00000..0xa3700000
```

Linux sibling 的原始 patch 也直接注明：

```text
GT7 Pro stock ADSP image spans 80.5 MiB (0x5080000), larger than upstream 0x3a80000
```

并在 `0001-arm64-dts-qcom-sm8750-add-realme-pista-and-adreno830.patch` 中把 `adspslpi_mem` 改为 `0x9ee00000/0x5080000`，同时将 `remoteproc_adsp` 固件名设为 pista 的 `adsp.mbn`/`adsp_dtb.mbn`。这进一步证明 80.5 MiB carveout 是板级事实，但仍属于 Linux `qcom_q6v5_pas` 合同，不能直接变成 UEFI PILDxe 的调用 ABI。


sibling Linux 项目 [sm8750-realme-pista.dts](../../pista-realme-gt7pro-linux/dts/qcom/sm8750-realme-pista.dts#L1237) 明确覆盖：

```dts
&adspslpi_mem {
    reg = <0x0 0x9ee00000 0x0 0x5080000>;
};
&remoteproc_adsp {
    firmware-name = "qcom/sm8750/realme/pista/adsp.mbn",
                     "qcom/sm8750/realme/pista/adsp_dtb.mbn";
    status = "okay";
};
```

这给出 Android PAS 使用的 ADSP carveout：`0x9ee00000..0xa3e80000`。MDT 原始第一段 PA 是 `0x9f300000`，整体 relocation delta 为 `-0x500000`；按 Linux carveout 作为目标基址离线计算：

```bash
python3 tools/validate_adsp.py \
  /home/Water500t/windows/adsp-firmware/device-image \
  --relocate-base 0x9ee00000
```

结果：

```text
adsp: relocated PA 0x9ee00000..0xa3e80000
OK: MDT headers, split files, and PIL window are consistent
```

这证明 Android PAS 的 relocation 解释与 MDT 范围自洽，也解释了为什么原始 MDT PA 看起来超出 UEFI 窗口。但它还没有证明 PILDxe 的 `OverrideElfAddr` 输入格式或 UEFI PAS 启动 ABI；不能仅凭这个结果接入启动。


设备连接后只读确认：

```text
remoteproc1 name: 3000000.remoteproc-adsp
state: running
firmware: adsp.mdt
DRIVER: qcom_q6v5_pas
OF_COMPATIBLE_0: qcom,sun-adsp-pas
GLINK edge: adsp
```

Android `/proc/iomem` 显示大段 `System RAM`，没有把 ADSP carveout 直接以 `adsp` 名称暴露出来；sysfs 也没有公开 `last_load_addr`。因此不能从 `/proc/iomem` 反推出 PAS 是否改变了 MDT 的固定 PA。

Android DT 的 remoteproc 合同使用：

```text
q6_adsp_dtb_mem: 0x9ed80000, 0x80000
adspslpi_mem:     0x9ee00000, 0x5080000
adsp_mem_heap:    动态 shared-dma-pool, 0xc00000
remoteproc-adsp:  memory-region = <adspslpi_mem q6_adsp_dtb_mem>
```

这与 UEFI 的静态 `PIL_Reserved` 不是同一个合同。Android 使用 `qcom_q6v5_pas`、reserved-memory 和 PAS 认证/加载；UEFI 当前只有 PILDxe 的通用配置解析，没有已验证的 `qcom_q6v5_pas` 等价启动入口，也没有公开的固定地址重定位协议。

结论不变：完整分片已经具备，但**不能把 MDT 的 PA 直接复制到 UEFI**；下一步若继续，必须逆向 PILDxe 的 `SetupMemoryRange`/`OverrideElfAddr` 数据来源，或获得与 UEFI 对应的 PAS/remoteproc 启动契约。

[MemoryMapLib.c](../overlay/Platforms/Realme/pistaPkg/Library/MemoryMapLib/MemoryMapLib.c#L17) 当前定义：

```text
PIL_Reserved: 0x89e00000 .. 0xa3700000
Display_Demura: 0xa3500000 .. 0xa6180000
```

ADSP MDT 的上界 `0xa4380000`：

- 超出当前 `PIL_Reserved` 上界 `0xa3700000` 约 13 MiB；
- 与 `Display_Demura` 区域重叠；
- 不能直接把 PILDxe 自动启动打开，否则可能覆盖显示保留区、UEFI 资产或其他 reserved memory。

`adsp_dtb` 位于 `0x9f280000`，落在当前 PIL 窗口内，但主 ADSP 映像整体不在安全窗口内。

## 最终范围对照

设备 MDT 的总 span：

```text
original: 0x9f300000 .. 0xa4380000
span:     0x5080000
```

Android PAS carveout：

```text
0x9ee00000 .. 0xa3e80000
```

将 MDT 整体 relocation 到 `0x9ee00000` 后，刚好满足 Android `adspslpi_mem` 的 `0x5080000` 大小。

但是在当前 UEFI 内存图中：

```text
PIL_Reserved:   0x89e00000 .. 0xa3700000
Display_Demura: 0xa3500000 .. 0xa6180000
```

relocation 后 ADSP 与 `Display_Demura` 重叠：

```text
0xa3500000 .. 0xa3e80000
```

所以问题不是简单扩大 `PIL_Reserved`；UEFI 需要独立的 ADSP carveout/显示保留区重排合同，而当前没有证据支持这种重排。
不能直接：

- 把 `AutoStartImages` 写进 DTS；
- 扩大 `PIL_Reserved` 覆盖到 `0xa4380000`；
- 把 ADSP segment 物理地址硬改成别的地址；
- 手工调用 PILDxe 未确认的 relocation/PAS 入口；
- 直接启动 ADSP 或写设备分区。

这些都需要先确认 Android 原厂 remoteproc 的实际 reserved-memory 合同：DT 的 `adspslpi_mem`、ADSP DTB 区域、PIL reserved 区域与 UEFI 自己的显示/内核保留区不能互相覆盖。

## 下一步所需分析

1. 对照 Android 原厂 `/proc/iomem`、reserved-memory 和 remoteproc debug 信息，确认 ADSP segment 地址是否由 PAS 固定加载，还是 Android remoteproc 对地址做了重定位/分配。
2. 读取 Android 当前 ADSP 相关内存区和 UEFI 启动前后可用内存范围；仅只读。
3. 研究 PILDxe 的 `SetupMemoryRange` / `OverrideElfAddr` / `ResvRegionStart` 配置字段，确认是否能通过官方 MDT 配置重定位，而不是硬改地址。
4. 只有确认一个不与 `Display_Demura`、Kernel、UEFI FD 重叠的加载合同后，才接入 ADSP 启动。

## XBL HOB 地址与 ABL/BootShim 覆盖关系

进一步核对 OTA ELF program headers、现有启动文档和 [BootShim.S](../overlay/BootShim/BootShim.S#L25) 后，确认不能把当前 `FD_Reserved` 当成仍存活的 XBL HOB 函数区：

- OTA `uefi.img` 的 AArch64 LOAD entry 是 `0xa7000000`；该 UEFI kernel/FV 镜像由 ABL 放入 `0xa7000000`。
- 当前 MemoryMapLib 将 `FD_Reserved` 定义为 `0xa7000000..0xa7100000`。
- BootShim 启动时将主 FD 复制到 `FD_BASE=0xa7100000`，自身先在 ABL 的 kernel load 区执行。
- PEI 的 XBL HOB 搜索若使用当前这个 `FD_Reserved` 地址，扫描到的是 ABL 装入的 Mu/BootShim 镜像内容，而非可假定未覆盖的原厂 XBL HOB 注册函数。

所以当前 boot 设计与 `PlatformPeiLib::GetXblHobAddresses` 期待的“XBL 函数仍位于 FD_Reserved”前提不匹配。`PlatformPeiLib` 源码实现了解析，但 pista SEC/DXE 配置中没有独立的 DTB extension 安装者；单纯把该库编译进来也不能安全恢复 XBL 地址。

**安全结论**：不能在现有 `0xa7000000` 区域扫描并调用未知 XBL 函数，也不能把猜测的地址塞进 `gEfiDtbExtensionHobGuid`。必须先从真实启动环境证明原厂 XBL HOB payload 在何处保留、生命周期如何，以及 ABL 是否传递它；当前证据显示现有 Mu 镜像已经占用该窗口。


本轮追踪确认 PILDxe 查找的 `uefipil.dtsi` 不是 `uefipil.cfg` 的内容，也不是 PILDxe 自己从普通文件系统加载。现有 Mu 代码的路径是：

1. [PlatformPeiLib/XblProtocols.c](../Mu-Silicium/Silicon/Qualcomm/QcomPkg/Library/PlatformPeiLib/XblProtocols.c#L105) 在内存映射的 `FD_Reserved` 区域扫描 XBL 注册函数；仅识别特定函数指令签名，再从函数体解析 `gEfiDtbExtensionHobGuid` 地址。
2. [PlatformPeiLib/PlatformPei.c](../Mu-Silicium/Silicon/Qualcomm/QcomPkg/Library/PlatformPeiLib/PlatformPei.c#L124) 若找到地址才构造 DTB Extension HOB；找不到则地址为 0，不创建该 HOB。
3. PILDxe 通过私有 DTBExtn protocol 封装查找 DTB extension HOB；无 HOB 时其扩展 DTB 指针为空，`uefipil.dtsi` 的 PIL 配置无法合并。
4. 当前启动路径由自制 [BootShim.S](../overlay/BootShim/BootShim.S) 将 UEFI 作为 ABL kernel entry，接收 FDT 并跳入 Mu；代码没有复制/转交 XBL 在 `FD_Reserved` 的注册函数或 DTB-extension HOB 负载。

因此，仅添加 `uefipil.cfg` RAW 或向主 `pista.dts` 填 PIL image 节点，仍不能复现 Qualcomm DTB Extension HOB 路径。当前 repo 中未找到该私有协议的 standalone 安装者，也未找到 `uefipil.dtsi` 内容或 XBL extension payload。不能扫描/调用任意 `FD_Reserved` 中未知地址，更不能伪造 HOB 指针。


PILDxe `0x8E14` 的入口参数是 image/config 上下文；随后：

- 通过 FDT 协议接口取得 `/soc/pil/pil_images` 下的 image node 列表；
- 遍历 node 指针数组，调用 FDT node/property 查询接口；
- 读取 node 的配置结构后进入 ELF/segment 处理入口；
- 失败路径直接回到 image 初始化错误处理，没有公开协议把单个 image node 从外部应用注入。

这说明 `ResvRegionStart/Size` 与 `OverrideElfAddr` 的语义依赖 FDT image-node 配置，不是 PILDxe 的独立 UEFI protocol 参数。当前 pista DT 没有 `/soc/pil/pil_images`，所以只把属性字符串加入 DT 不能构成完整启动合同；至少还缺 image node、firmware 名称、reserved-memory、PAS/认证配置和加载顺序。


对当前 `PILDxe.efi` 的字符串和反汇编做了离线复核：二进制仅包含这些配置字段名：

```text
ResvRegionStart
ResvRegionSize
OverrideElfAddr
ImageLoadInfoBase
ImageLoadInfoSize
AutoStartImages
RetailImages
```

当前工作区的完整 `pista.dts`、所有 `*.dts`/`*.dtsi`、PILDxe 配置文件和 overlay 中，没有这些字段的实例化配置；也没有一个公开的 UEFI 协议头或已恢复的调用 ABI，能安全地向 PILDxe 传入 relocation 合同。PILDxe 还会对 ELF 的 reserved start/size 与 ELF 元数据做一致性检查，不能仅把一个布尔 `OverrideElfAddr` 打开就认为能安全重定位。

可复现的只读证据：

```bash
strings -a -t x overlay/Binaries/pista/QcomPkg/Drivers/PILDxe/PILDxe.efi \
  | grep -E 'ResvRegionStart|ResvRegionSize|OverrideElfAddr|AutoStartImages|RetailImages'
grep -R -E 'ResvRegionStart|ResvRegionSize|OverrideElfAddr|AutoStartImages' \
  overlay/Resources/DTBs Mu-Silicium/Platforms --include='*.dts' --include='*.dtsi' --include='*.inc'
```

第一条只证明 PILDxe 支持这些配置字段，第二条在当前树中没有对应配置实例。故不能继续添加 `AutoStartImages`、伪造 `/soc/pil` 或扩大 PIL 内存窗口。
