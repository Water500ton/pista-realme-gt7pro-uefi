# 17 · 原厂 UEFI/OTA 逆向结论

> 2026-12-01。只读分析全量 OTA 的 `uefi`、`abl`、`imagefv`，未执行设备写操作。

## OTA 文件

全量 OTA：`/home/Water500t/Downloads/17.0.112.zip`

已提取：

```text
uefi.img      2,797,568 B，ELF64 AArch64
abl.img         278,528 B，ELF32 ARM
imagefv.img     114,688 B，ELF32 ARM
```

## ABL 结论

ABL 是 ARM32 ELF，只有一个主要可执行段，字符串/原始扫描没有：

```text
ADSP / adsp / PILDxe / GlinkDxe / remoteproc / firmware_mnt / lpass
```

因此 ABL 不是 ADSP/PAS 启动入口。

## 原厂 UEFI 结论

`uefi.img` 是 ELF64，内部包含一个 FV/嵌套容器；扫描可读字符串没有发现：

```text
PILDxe
PmicGlinkDxe
GlinkDxe
adsp.mdt
AutoStartImages
OverrideElfAddr
remoteproc
```

FV 起始位置存在一个大 FFS/嵌套容器和多个 `MZ` 数据区域，说明驱动可能被压缩或嵌套打包；当前镜像没有暴露可直接读取的 PILDxe 配置文本。`imagefv.img` 同样没有 ADSP/PIL 可读标记。

这轮没有从 OEM UEFI 提取出可直接复用的 `ResvRegionStart/Size`、`OverrideElfAddr` 或 PAS 调用 ABI。

## 当前可复用证据

最可靠的 relocation 合同仍来自 sibling Linux pista DTS：

```dts
&adspslpi_mem {
    reg = <0x0 0x9ee00000 0x0 0x5080000>;
};
&remoteproc_adsp {
    firmware-name = "qcom/sm8750/realme/pista/adsp.mbn",
                     "qcom/sm8750/realme/pista/adsp_dtb.mbn";
};
```

原始 MDT 整体重定位到 `0x9ee00000` 后，范围为 `0x9ee00000..0xa3e80000`，离线校验通过。

但 Android 使用 `qcom_q6v5_pas`，当前 UEFI 没有已确认等价 ABI。不能把 Linux DTS relocation 直接转换成 UEFI PILDxe 配置。

### 最终屏显版本（2026-12-01）

第一版 probe 日志走 DEBUG serial，用户拍摄的屏幕看不到；故改为在 DXE console 直接显示，并停留 15 秒自动继续。APRlORI 中只保留一个、且位于 PILProxy/PILDxe 之前的 probe entry。屏幕将显示：

```text
PistaDtbExt probe
DTB extension HOB: ABSENT
```

或：

```text
PistaDtbExt probe
DTB extension HOB: PRESENT
size=... addr=0x... (not dereferenced)
```

屏幕提示 `No ADSP load attempted. Auto-continue in 15 seconds.`。Probe 仅通过 `GetFirstGuidHob` 读取 GUID HOB list 并复制 HOB data 的一个 PHYSICAL_ADDRESS 数值；不解引用该值、不 Locate/调用 DTBExtn protocol、不调用 PILDxe/PILProxy load、不碰 PMIC/SPMI/Glink。

最终构建与验证：

```text
build: PROGRESS - Success
FVMAIN: 108 FFS files
image structure: OK
overlay: 0 errors, 0 warnings
patch checks: all pass
unit tests: 63 passed
SHA-256: 66be5630be95fa075570c9e69594f4245b8c4dcb20b9cb3025afcb0dde341852
```

镜像路径：`dist/Mu-pista.img`。建议通过 `fastboot boot` 临时启动，拍下 15 秒探针页，之后自动继续到菜单。该测试只确认 DTB-extension HOB 是否存在；即使报告 `PRESENT`，下一步仍须验证 payload 格式/生命周期及 ADSP carveout 内存冲突，不能直接启用 PIL。


为得到下一步可测试证据，加入了 `PistaDtbExtProbe` DXE：

- 在 PILDxe/PILProxyDxe 之前由 APRIORI 调度；
- 只调用 `GetFirstGuidHob(&gEfiDtbExtensionHobGuid)`；
- 只打印 HOB 是否存在、数据大小和其中的 extension address；
- 不解引用 extension address；
- 不调用 DTB Extension protocol；
- 不启动 ADSP、不访问 PMIC/SPMI、不发送 GLINK 消息。

构建结果：

```text
FVMAIN: 108 FFS files
image structure: OK
overlay: 0 errors, 0 warnings
unit tests: 63 passed
image SHA-256: 5278a80661ea5766a15954edde12a8f3a6e54863e490415016a602317999e9ad
```

临时启动该镜像后，UART 预期出现以下之一：

```text
PistaDtbExt: DTB extension HOB absent
```

或：

```text
PistaDtbExt: HOB present size=... extension=0x... (not dereferenced)
```

该候选的目的只是回答 XBL DTB Extension HOB 是否穿过 ABL→BootShim→Mu；它不会改变 ADSP/PIL 内存合同，也不会让 `PMIC_RTR_ADSP_APPS` 自动上线。

原厂 UEFI 容器扫描没有找到可直接复用的 ADSP 启动配置；继续工作需要更强的 UEFI FV 解压/嵌套容器解析，或原厂 UEFI 符号/配置输入。当前不能安全启用 `AutoStartImages`、扩大 PIL 内存窗口、修改 MDT 地址或手工启动 PAS。
