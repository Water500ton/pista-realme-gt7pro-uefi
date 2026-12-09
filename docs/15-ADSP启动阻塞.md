# 15 · ADSP 启动逆向结论：当前工作区缺少可安全复用的启动输入

> 2026-12-01。该页记录方案 1（复用 PILDxe/PILProxyDxe/PmicGlinkDxe）继续逆向后的结论。

## 结论

当前 5V 失败点已经定位为：`GlinkDxe` 的 `RegisterLink` 成功，但 `PollLink` 一直超时，`SMEM/lpass` 远端没有上线。

方案 1 的进一步检查确认：

- 原厂设备树的 ADSP 节点是 `remoteproc-adsp@03000000`，固件名为 `adsp.mdt`、`adsp_dtb.mdt`，内存区、PAS、SMEM 和 `lpass` GLINK edge 均有描述。
- 当前 UEFI APRIORI 已加载 `PILProxyDxe`、`PILDxe`、`GlinkDxe`，随后加载 `PmicGlinkDxe`。
- PILDxe 二进制包含 `AutoStartImages`、`RetailImages`、`/soc/pil/pil_images` 等配置解析字符串；这表明它支持配置驱动的 PIL 自动启动。
- 当前完整 `pista.dts` 没有 `/soc/pil` 节点，也没有 `AutoStartImages` 属性。
- 工作区没有 `adsp.mdt`、`adsp_dtb.mdt` 或同类 ADSP 固件文件；在仓库、overlay Binaries 和工作区 sibling 中均未找到。
- `PmicGlinkDxe` 有 `pmic_glink_set_uefi_load_adsp` 字符串，但目前从二进制可确认的内容只是其 GLINK 属性/服务代码存在，尚未找到一个可公开调用、能代替 remoteproc/PIL 加载并且有完整参数契约的 UEFI 协议入口。

## 为什么现在不能继续写代码

启动 ADSP 至少需要：

1. 真实的 `adsp.mdt` 与 `adsp_dtb.mdt` 来源；
2. 与本机 DT/SM8750 匹配的 PAS 加载、认证、内存区域和启动顺序；
3. 已验证的 PILDxe/remoteproc 调用入口或原厂配置节点。

当前缺少第 1 项，且第 3 项没有完整 ABI。直接增加 `AutoStartImages`、伪造 `/soc/pil` 或手工调用未知函数都会在没有固件和契约的情况下启动远端处理器，风险高，也无法让 `charger_pd` 真正上线。

## 当前可交付状态

- OTG GLINK 客户端、失败清理、远端 intent 生命周期和 63 项离线回归仍然有效。
- 最终诊断镜像能确认：`LocateGlink=Success`、`RegisterLink=Success`，但 `link poll timeout`。
- 真机尚未刷写或操作；没有写 PMIC/SPMI 寄存器。

## 下一步所需输入

需要用户提供或在工作区放入与本机原厂固件匹配的 ADSP 固件来源（通常来自原厂 `vendor/firmware` 或同等受信来源），并确认允许分析其加载布局。拿到后再继续：

1. 对照 `PILDxe` 的 `/soc/pil` 配置结构建立离线解析；
2. 验证 `adsp.mdt`/`adsp_dtb.mdt` 是否能由现有固件卷/分区访问；
3. 只在有完整 ABI 和固件输入后，接入 Windows 入口前的 ADSP 启动；
4. 再验证 `[G3] link up`、`[G4] Open`、属性 ACK 和 VBUS。

## OTA 进一步检查（2026-12-01）

用户提供了全量 OTA：`/home/Water500t/Downloads/17.0.112.zip`，SHA-256：

```text
c2eb477050deb6c2e7d16cc8ab3c3b8b8e048b74ddc5bd5f80cfcf1de757782d
```

使用 `payload-dumper-go -l` 确认 OTA 包含独立 `dsp` 分区（67 MiB）和 `vendor` 分区（651 MiB）。已只读提取：

- `adsp-firmware/ota-dsp/dsp.img`：64 MiB，ext4；根目录有 `adsp/`、`cdsp/`、`sdsp/`。
- `dsp.img:/adsp/` 只有音频/算法动态模块（`.so.1`、`fastrpc_shell_0` 等），没有 `adsp.mdt` 或 `adsp_dtb.mdt`。
- `vendor.img`：EROFS；使用本机 `/home/Water500t/bin/fsck.erofs --extract` 成功提取。`vendor/firmware` 中包含大量 CAMERA_ICP、evass 等 MDT/分片，但未发现名为 `adsp.mdt`、`adsp_dtb.mdt`、`adsp.bNN` 或 `adsp_dtb.bNN` 的主 ADSP 固件。
- 用户提供的 `adsp-firmware/adsp.mdt`（8204 B）和 `adsp_dtb.mdt`（4044 B）仍是孤立 MDT 头；program headers 要求约 39 MiB 和 155 KiB 的配套数据，当前没有对应 `.b00…` 分片。

因此全量 OTA 没有直接提供 PILDxe 所需的主 ADSP 分片，不能仅靠 OTA vendor/dsp 目录完成安全启动接入。下一步仍需从设备 `/vendor/firmware_mnt/image` 或原厂 firmware 镜像中完整提取 `adsp.b*` / `adsp_dtb.b*`，或者取得可访问这些文件的原厂分区镜像。
