# `android_boot/` — 安卓引导镜像输入目录

请把从你手机**当前活动槽位**提取的以下三个分区镜像放到本目录（不要提交到 Git，`.gitignore` 已自动忽略 `*.img`）：

| 文件名（支持带 `_a` / `_b` 后缀） | 是否必需 | 用途 |
|---|---|---|
| `boot.img`（或 `boot_a.img` / `boot_b.img`） | **必需** | 提取未压缩 Android 内核并继承原分区大小与 AVB 属性，打包生成 `dist/Mu-pista-android.img` |
| `vendor_boot.img`（或 `vendor_boot_a.img` / `vendor_boot_b.img`） | 推荐 | 与 `init_boot.img` 一起用于校验三件套并可选解包生成 `dist/esp_linux/`（ESP Linux 启动素材） |
| `init_boot.img`（或 `init_boot_a.img` / `init_boot_b.img`） | 推荐 | 同上 |

## 一键打包

放好上述文件后，在仓库根目录运行：

```bash
./scripts/pack_android.sh
```

完成后会在 `dist/` 生成：
- `dist/Mu-pista-android.img`：免切槽单文件 UEFI + Android 引导镜像（含完整 96 MB AVB footer，可直接 `fastboot boot` 测试或单槽刷入当前活动槽位 `boot_a`/`boot_b`）。
- `dist/esp_linux/`（当 `vendor_boot.img` 与 `init_boot.img` 均存在时自动生成）：可供 ESP 分区 / GRUB / EFI stub 使用的 `Image.efi`、`initrd.img`、`pista.dtb`、`cmdline.txt`、`grub.cfg`。
