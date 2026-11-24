#!/usr/bin/env python3
"""为 pista 的 Qualcomm/OPLUS 预编译 DXE 驱动打上 Project-Silicium (Pakala/SM8750) 补丁。

背景：
  此前在 Mu 下把 PmicDxe / ClockDxe / TzDxeLA / UFSDxe 单独或组合加进来都会卡死/无块设备。
  对照 Mu-Silicium 里同为 OPLUS SM8750 (Pakala) 的 dodge (OnePlus 13) / pagani (Ace 5 Pro)
  发现：它们都不是直接用原厂未改动的 .efi，而是对 9 个驱动打了二进制补丁（*.patched.efi）。

  其中 SPMI / ClockDxe / TzDxeLA / UFSDxe / UsbConfigDxe / UsbMsdDxe 与 pagani 的代码段
  完全一致（仅 PDB 构建路径的几个字符不同）；PmicDxe / ButtonsDxe / QcomChargerDxeLA 经
  llvm-objdump 反汇编逐指令核对，全部精确命中对应函数。

用法：
  python3 tools/patch_drivers.py            # 生成 *.patched.efi 并更新对应 .inf
  python3 tools/patch_drivers.py --check    # 仅校验补丁产物是否一致
"""
import argparse
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DRV_ROOT = REPO / "overlay/Binaries/pista/QcomPkg/Drivers"

# 每个驱动的补丁定义：(文件偏移, 期望原字节hex, 替换字节hex, 说明)
# 若含 append_page，则在文件尾追加指定页（用于 UFSDxe 的 .extra 节）。
PATCHES = {
    "PmicDxe": {
        "hunks": [
            (0x0041B4, "0c620094", "1f2003d5",
             "pm_pmicdxe_init: nop 掉第 2 个初始化子调用 (0x1c9e4)"),
            (0x0041BC, "575b0094", "1f2003d5",
             "pm_pmicdxe_init: nop 掉第 3 个初始化子调用 (0x1af18)"),
            (0x009754, "fd7bbea9f30b00f9", "e0031f2ac0035fd6",
             "EFI_DeadBatteryCheck: 直接 mov w0, wzr; ret（跳过 OPLUS 电量/I2C/分区检查）"),
            (0x01C35C, "ffc300d1fd7b01a9", "e0031f2ac0035fd6",
             "SDAM BOOT Error Code 检查: 直接 mov w0, wzr; ret"),
            (0x027A70, "b2a9ff97", "e0031f2a",
             "跳过 PMIC 外设寄存器写入循环里的 0x12138 调用（返回 0）"),
        ],
    },
    "SPMI": {
        "hunks": [
            (0x002DA8, "fd7bbda9f65701a9", "e0031f2ac0035fd6",
             "SPMI 通道/中断清理函数: 直接 mov w0, wzr; ret"),
        ],
    },
    "ClockDxe": {
        "hunks": [
            (0x00C6B0, "79ffff97", "e0031f2a",
             "跳过时钟初始化循环里的 0xc494 调用（返回 0，与 pagani 一致）"),
        ],
    },
    "TzDxeLA": {
        "hunks": [
            (0x00F5B0, "00000000", "01000000",
             "置位初始化标志（与 dodge/pagani/annibale 一致）"),
        ],
    },
    "UFSDxe": {
        "hunks": [
            (0x000E5C, "64aa0300", "64aa0400",
             "PE NumberOfSections: 3 -> 4"),
            (0x000EA8, "00500200", "00600200",
             "PE SizeOfImage: 0x25000 -> 0x26000"),
            (0x000FD8,
             "00" * 40,
             "2e657874726100000010000000500200001000000050020000000000000000000000000020000060",
             "新增 .extra 代码节头 (VA=0x25000, Size=0x1000, RX)"),
            (0x00A998, "8305009480fdff35", "21008052cd050094",
             "UFS 链路初始化参数修补"),
            (0x0106E8, "08a45239", "08008052",
             "UFS 电源/PHY 状态检查修补（与 pagani 一致）"),
            (0x01191C, "5afeff97", "b94d0014",
             "跳转到 .extra (0x25000) 先执行 0x106d0 再调用 0x11284"),
        ],
        "append_page": (
            "b4adff9780000035e00313aa9eb0ff9744b2ff17"
            "e10300aae00313aa5ea7ff97e00301aac0035fd6"
        ),
    },
    "ButtonsDxe": {
        "hunks": [
            (0x0036B8, "48208052d6ffff17", "a8018052edffff17",
             "电源键映射为回车键 (0x0d) 供 UEFI 菜单选择"),
        ],
    },
    "QcomChargerDxeLA": {
        "hunks": [
            (0x0071E8, "20013fd6", "1f2003d5", "nop 充电器协议回调 #1 (blr x9)"),
            (0x00F92C, "00013fd6", "1f2003d5", "nop 充电器协议回调 #2 (blr x8)"),
            (0x00F950, "00013fd6", "1f2003d5", "nop 充电器协议回调 #3 (blr x8)"),
            (0x00F974, "00013fd6", "1f2003d5", "nop 充电器协议回调 #4 (blr x8)"),
            (0x0126EC, "fd7bbea9f44f01a9", "e0031f2ac0035fd6",
             "跳过充电状态查询函数 (mov w0, wzr; ret)"),
        ],
    },
    "UsbConfigDxe": {
        "hunks": [
            (0x004BB0, "28010034", "09000014",
             "无条件跳过 0x4bb4..0x4bd0 回调 (cbz -> b)"),
        ],
    },
    "UsbMsdDxe": {
        "hunks": [
            (0x00403C, "08108052", "08008052",
             "SCSI Inquiry RMB 位清零 (0x80 -> 0x00)"),
        ],
    },
}


def apply_driver(name: str, spec: dict, check_only: bool) -> bool:
    ddir = DRV_ROOT / name
    orig_path = ddir / f"{name}.efi"
    patched_path = ddir / f"{name}.patched.efi"
    inf_path = ddir / f"{name}.inf"

    if not orig_path.is_file():
        print(f"ERROR: 缺少原版驱动 {orig_path}", file=sys.stderr)
        return False

    buf = bytearray(orig_path.read_bytes())
    for off, exp_hex, rep_hex, desc in spec["hunks"]:
        exp = bytes.fromhex(exp_hex)
        rep = bytes.fromhex(rep_hex)
        assert len(exp) == len(rep), f"{name} @0x{off:x} length mismatch"
        cur = bytes(buf[off:off + len(exp)])
        if cur != exp:
            print(f"ERROR: {name} @0x{off:x} 原字节不匹配:\n"
                  f"  期望: {exp_hex}\n  实际: {cur.hex()}\n  ({desc})",
                  file=sys.stderr)
            return False
        buf[off:off + len(rep)] = rep

    if "append_page" in spec:
        code = bytes.fromhex(spec["append_page"])
        buf += code.ljust(0x1000, b"\x00")

    expected_bytes = bytes(buf)

    if check_only:
        if not patched_path.is_file():
            print(f"ERROR: 缺少 {patched_path}", file=sys.stderr)
            return False
        if patched_path.read_bytes() != expected_bytes:
            print(f"ERROR: {patched_path} 内容与补丁定义不一致", file=sys.stderr)
            return False
        inf_text = inf_path.read_text()
        if f"PE32|{name}.patched.efi|*" not in inf_text:
            print(f"ERROR: {inf_path} 未指向 {name}.patched.efi", file=sys.stderr)
            return False
        print(f"  OK  {name:18s} ({len(spec['hunks'])} hunks)")
        return True

    patched_path.write_bytes(expected_bytes)

    # 更新 INF 指向 .patched.efi
    inf_text = inf_path.read_text()
    new_inf, count = re.subn(
        rf"PE32\|{re.escape(name)}(?:\.patched)?\.efi\|\*",
        f"PE32|{name}.patched.efi|*",
        inf_text,
    )
    if count != 1:
        print(f"ERROR: {inf_path} 中未找到唯一 PE32 条目 (count={count})", file=sys.stderr)
        return False
    inf_path.write_text(new_inf)
    print(f"  PATCHED {name:18s} ({len(spec['hunks'])} hunks"
          f"{' + .extra' if 'append_page' in spec else ''}) -> {patched_path.name}")
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="仅校验补丁产物")
    args = ap.parse_args()

    ok = True
    for name, spec in PATCHES.items():
        if not apply_driver(name, spec, args.check):
            ok = False
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
