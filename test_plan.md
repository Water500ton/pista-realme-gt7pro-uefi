# Pista Linux Direct Boot - Test Plan (m52)

## 当前状态

| 项 | 值 |
|---|---|
| 固件 + 内嵌内核 | `dist/m52_embedded.img`（18 MB，boot_a 可刷） |
| 内核 | `out/boot/Image` 36 MB，含 EFI stub（`MZ` + 0x38 `ARM\x64`） |
| DTB | `overlay/.../pistaPkg/FdtBlob/sm8750-realme-pista.dtb` 1.6 MB |
| 负载卷 | `FV.PISTA_PAYLOAD` 40 MB，已编译进 FD（见 `docs/09`） |
| 离线校验 | `python3 tools/check_image.py` → OK |

## 测试顺序

### Stage 0: 离线校验（不需要手机）

```bash
python3 tools/verify_overlay.py     # 0 errors
python3 tools/check_image.py        # OK: 固件结构校验通过
```

### Stage 1: 刷入并观察

```bash
fastboot flash boot_a dist/m52_embedded.img
fastboot reboot
```

期望：
- Project Silicium logo
- 自动进 `Pista Linux Loader (embedded FV payload)`
- 打印 `FD : 0xA7100000 - 0xA9C00000`、`找到负载卷`、内核/DTB 大小
- `LoadImage(内核 ...)` → `StartImage(内核)...`
- 内核打印（若有 console）或直接接管

### Stage 2: 失败时的手工定位（进 Shell 后）

```
> LinuxLoaderApp -info          # 只打印：内存图 / 负载卷 / 文件清单 / 段信息
> LinuxLoaderApp               # 真正启动
> bcfg boot dump               # 确认 Boot00A0 在不在
```

判定：
- 打印 `负载卷不可用` → FD 里没有负载卷（FDF/尺寸问题，先跑 `check_image.py`）
- `LoadImage` 报 `Security Violation` → 内核 PE 没过 Mu 的策略（重跑 `sync_payload.py`）
- `StartImage` 后黑屏/重启 → 内核 stub 已跑，看 pstore

### Stage 3: 内核日志

```bash
adb shell cat /sys/fs/pstore/pmsg-ramoops-*
```

## 关闭/恢复自动引导

```bash
# 进 Shell 后关掉自动引导（下次启动停在 BDS）
setvar PistaAutoBoot = 0x00
```

## 回退

```bash
fastboot flash boot_a dist/stock/boot.img   # 原厂
# 或
fastboot flash boot_a dist/c4.img           # 已知能到 BDS 的纯固件
```
