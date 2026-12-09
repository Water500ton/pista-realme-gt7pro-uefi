# 18 · 交接：Windows UFS ESP 直启就绪 & OTG/ADSP 阻塞结论

- 日期：2026-12-01 17:33
- 机型：realme GT7 Pro（`pista` / RMX5010，Snapdragon 8 Elite / SM8750 / Pakala）
- 仓库：`/home/Water500t/windows/pista-realme-gt7pro-uefi`

---

## 1. 当前状态与可直接测试的产物

已切换到**内置 UFS ESP 优先直启**路线，先跑通 `PistaAcpi -> \EFI\Microsoft\Boot\bootmgfw.efi` 与 Windows ARM64 内核 bring-up，不被 UEFI 侧反向 5V OTG 供电卡住。

| 产物 | 路径 | 说明 |
| --- | --- | --- |
| UEFI 启动镜像（最新） | `/home/Water500t/windows/pista-realme-gt7pro-uefi/dist/Mu-pista.img` | 4.6 MB，`PistaAcpi` 优先扫描内置 UFS/FAT 卷上的 `\EFI\Microsoft\Boot\bootmgfw.efi`，命中即跳过 ADSP/TZ 探测与 OTG 等待，直接安装 4 张 ACPI 表并启动；全部 63 项单测 + `patch_drivers.py --check` + `verify_overlay.py` + `build_acpi.py --check` + `check_image.py` 通过 |
| Windows ARM64 ESP 镜像（`recovery_b`） | `/home/Water500t/windows/win11-arm64/win_esp_recovery_b.img` | 100.00 MiB（`104,857,600` B），UFS 4K 原生扇区（4096 B/sector）FAT16，含 `\EFI\Microsoft\Boot\bootmgfw.efi`（来自官方 `bootaa64.efi`）、`bcd`、`fonts/`、`resources/`、`boot/boot.sdi`（不保留原 `ESP Linux`） |
| Windows 11 ARM64 官方 ISO | `/home/Water500t/windows/win11-arm64/Windows11_Client_arm64_zh-cn_26300_9457.iso` | 8.2 GiB，已下完并已用 `7z` 解出 `efi/` 与 `boot/` 至 `/home/Water500t/windows/win11-arm64/extracted/`；`sources/boot.wim` 大小 667 MiB（`700,187,372` B） |
| OTA 固件解包素材 | `/home/Water500t/windows/adsp-firmware/ota-fw/` | 从 `/home/Water500t/Downloads/17.0.112.zip` 提取的 `tz.img`、`hyp.img`、`xbl_config.img`（均明文 AArch64 ELF） |

### 已完成的真机里程碑（2026-12-01 17:44）
- 修复 [MemoryMapLib.c](overlay/Platforms/Realme/pistaPkg/Library/MemoryMapLib/MemoryMapLib.c) 漏保留的 Gunyah Hypervisor / TZ / SecVM / LLCC 区域（`0x80000000..0x81960000`、`0x82700000..0x89E00000`、`0xBD930000..0xBE130000`、`0xD8000000..0xD8600000`、`0xF3800000..0xFC800000`、`0xFF800000..0x100000000`），解决了 `bootmgfw.efi` 访问 `0x80000000` 触发 `ESR=0x96000010` 同步外部异常的问题。
- **真机已验证打通 `PistaAcpi -> 4 张 ACPI 表安装 -> \EFI\Microsoft\Boot\bootmgfw.efi`**：Windows Boot Manager 界面已成功在真机点亮显示！

### 下一步操作命令（VAB 安全）
> **严禁**切 A/B 槽位，**严禁**碰 `recovery_a` / `xbl` / `abl` / `modem` / `efs`。

`recovery_b` 已刷好 `win_esp_recovery_b.img`，`dist/Mu-pista.img`（17:40 版）已包含上述 `MemoryMapLib.c` 修复。下一步直接把 `sources/boot.wim`（667 MiB）放进一个 >1 GiB 的 FAT32 分区（或外接供电 Hub 的 U 盘）并配好 `BCD` 测试 WinPE 内核启动。

---

## 2. 本轮已真机证实的 OTG / ADSP 硬件与固件结论（避免重复踩坑）

1. **SPMI 直写 `PMIH010X` 不可行（硬件 XPU 拦截）**
   - AP（`EE0`）对 Bus 0 SID 7 `PMIH010X` 可只读（27 个外设，`0x2600/0x2700/0x2900` 读回正常）。
   - AP 调 `Spmi->Rmw` 写 `0x2752`（`SCPQ_HS_DCDC`）触发硬件同步外部异常：**`ESR=0x96000010`、`FAR=0x0C7BF008`**，证实 SPMI Arbiter 硬件将 `0x2700` 写权限锁给 **ADSP (`EE2`)**。
   - `pista.dts` 显式配置 `qcom,otg_boost_src = <0>`（PMIC 内部升压），无外置 GPIO 升压路径。
2. **UEFI 下启动 ADSP 的精确阻塞点（`TZ_PIL_INIT_ID` 持续返回 `QCOM_SCM_INTERRUPTED`）**
   - `modem` FAT16 分区在 UEFI 中原生挂载（`fs 1/8`），`\image\adsp_dtb.mdt` 与 `\image\adsp.mdt` 可正常读取；`MemoryMapLib.c` 已对齐原厂 `PIL_Reserved`（`0x89E00000..0xA3E80000`）。
   - `TZ_PIL_IS_SUBSYS_SUPPORTED_ID`（`0x42000207` / `0x02000207`）成功返回 `dtb=1, adsp=1`。
   - **核心阻塞**：`TZ_PIL_INIT_ID`（SMC64 `0x42000201` 和 SMC32 `0x02000201`）在以下所有条件下均连续返回 `r0 = 0x1 (QCOM_SCM_INTERRUPTED)`，按 Linux `__scm_smc_do_quirk`（`a0 = 1, a6 = prev_r6`）恢复时 `r6` 严格逐次 `+1`（实测 5001 次 `0xBD38E7CA -> 0xBD38FB52` 仍不结束）：
     - 已移除 `SHM_CREATE` 并按 Linux `qcom_scm.c` 将 4K 对齐 MDT 设为 `EFI_MEMORY_UC`；
     - 已屏蔽 `CNTV_CTL_EL0 = 0`，且实测 `EL=1, DAIF=0x300, ISR=0x0, PMR=0xF8, GRP1=1, HPPIR1=1023, GICD/GICR0 pend=0 act=0`；
     - 调用原厂 `PILDxe.efi -> TzDxeLA.efi -> ScmDxeCompat.efi`（`ProcessPilImage(L"FULL_ADSP")`）同样死循环在 `ScmDxeCompat 0x720c (b.gt)` 直至看门狗重启；
     - 反汇编 Gunyah `hyp.img`（`0x644c0 -> 0x64640 -> 0x14460 -> 0x649b8`）证实 EL2 正常转发了恢复请求给 EL3 (`tz.img`)；反汇编 `abl.img`（`LinuxLoader`）证实 ABL 只做 `TZ_MILESTONE_SET_ID + ExitBootServices()`，且 Linux 在 ABL 之后能正常启动 ADSP。
   - **注意**：中途放弃未完成的 `TZ_PIL_INIT_ID` 会把 TZ 全局锁留在 `-12 (QCOM_SCM_V2_EBUSY)`，因此在 `PistaAcpi.c` 中已移除默认路径上的 `PistaAdspEnsureStarted()` 调用，确保不污染 Windows 启动环境。

---

## 3. 下一会话建议推进步骤

1. **先验证 `PistaAcpi -> bootmgfw.efi`**：根据用户实拍的 `recovery_b` 启动画面确认 `bootmgfw.efi` 能正常拉起并解析 ACPI + BCD。
2. **跑通 WinPE ARM64（RAMDisk）**：
   - 将 `sources/boot.wim`（667 MiB）放到足够大的 UFS FAT32 分区（如 LUN 0 上划出的 ESP/分区，或通过外接供电 Hub 的 U 盘）并配好 `BCD`（可开 `testsigning on` / `nointegritychecks on`），验证 `winload.efi -> ntoskrnl.exe` 是否能用我们现有的 4 张 ACPI 表（FADT/MADT/GTDT/DSDT）和 SimpleFb GOP 亮屏进 WinPE。
3. **补全 Windows 内核驱动与 DSDT**：
   - WinPE 跑通后，从 `sm8750.dtsi` 提取 UFS 控制器（`0x01D84000`）与 USB（`dwc3`）资源写入 `overlay/Platforms/Realme/pistaPkg/Acpi/DSDT.asl` 并用 `tools/build_acpi.py` 重生成 `AcpiTables.h`，配合高通 ARM64 `qcufs` 驱动实现内置 UFS 识别。
4. **如需打包带 Android 双启的 `Mu-pista-android.img`**：从 `/home/Water500t/Downloads/17.0.112.zip` 用 `payload-dumper-go -p boot,vendor_boot,init_boot` 提取三件套放到 `android_boot/` 后运行 `./scripts/pack_android.sh`。
5. **（可选专项）UEFI 反向 5V OTG**：如后续仍需免供电 Hub 直插 U 盘，在 `DXE.inc` 中二分排查 `ArmGicDxe` / `TzDxeLA` / `PILDxe` / `SPSSDxe` / `QcomChargerDxeLA` 是哪一个导致 `TZ_PIL_INIT_ID` 被 EL3 持续抢占返回 `r0=1`。
