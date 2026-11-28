# 06 · 卡 Fastboot / 启动失败排查

## 1. 冷启动被 `avb_slot_verify` 退回 Fastboot
- **现象**：`fastboot boot` 正常，但 `fastboot flash boot_a` 后冷启动退回 fastboot，提示 `ERROR_INVALID_METADATA`。
- **原因**：`boot_a` 分区末尾残留旧的 `AVBf` footer，而新镜像未补齐 96 MB 完整分区大小与有效 AVB footer。
- **解决**：使用 `./scripts/pack_android.sh`（内部调用 `avbtool add_hash_footer` 补齐 96 MB 与 `AVB0`+`AVBf`）。

## 2. 按键无反应（`KeypadDP=Not Found`）
- **原因**：使用 EDK2 标准 `PartitionDxe` 导致 `OplusProject.efi` 无法通过高通私有 GUID 读取 `ocdt`，进而 `ButtonsDxe` 中止。
- **解决**：确保 `APRIORI.inc` 与 `DXE.inc` 使用高通原厂 `DiskIoDxe` 与 `PartitionDxe`。

## 3. UEFI Shell 刷屏卡死
- **原因**：UFS 上存在 145 个 `BLK` 块设备，Shell 默认 `map` 枚举刷屏阻塞。
- **解决**：`PlatformBootManager.c` 启动 Shell 时已附加 `-nostartup -nomap`。
