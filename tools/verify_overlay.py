#!/usr/bin/env python3
"""Static sanity checks for the pista Mu-Silicium overlay."""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
OV = os.path.join(ROOT, "overlay")
PKG = os.path.join(OV, "Platforms/Realme/pistaPkg")
BIN = os.path.join(OV, "Binaries/pista")
errors = []
warns = []


def need(path, label):
    if not os.path.exists(path):
        errors.append(f"missing {label}: {os.path.relpath(path, ROOT)}")


for f in ("pista.dsc", "pista.fdf", "pista.dec", "DeviceBuild.py", "Include/APRIORI.inc",
          "Include/DXE.inc", "Include/RAW.inc", "Library/MemoryMapLib/MemoryMapLib.c",
          "Library/MemoryMapLib/MemoryMapLib.inf",
          "Library/ConfigurationMapLib/ConfigurationMapLib.c",
          "Library/ConfigurationMapLib/ConfigurationMapLib.inf"):
    need(os.path.join(PKG, f), f)

need(os.path.join(OV, "Resources/Configs/pista.toml"), "pista.toml")
need(os.path.join(OV, "Resources/DTBs/pista.dtb"), "pista.dtb")
need(os.path.join(BIN, "RawFiles/SecParti.cfg"), "SecParti.cfg")

# Every INF referenced from APRIORI/DXE must exist and point at a real PE32
for inc in ("Include/APRIORI.inc", "Include/DXE.inc"):
    text = open(os.path.join(PKG, inc)).read()
    for m in re.finditer(r"^\s*INF\s+(\S+\.inf)\s*$", text, re.M):
        inf = m.group(1)
        if not inf.startswith("Binaries/"):
            continue
        path = os.path.join(OV, inf)
        if not os.path.isfile(path):
            errors.append(f"{inc}: missing INF {inf}")
            continue
        body = open(path).read()
        for ef in re.findall(r"PE32\|([^|]+)\|", body):
            if not os.path.isfile(os.path.join(os.path.dirname(path), ef.strip())):
                errors.append(f"{inf}: missing PE32 {ef}")
        if "FILE_GUID" not in body:
            warns.append(f"{inf}: no FILE_GUID")

# DSC references
dsc = open(os.path.join(PKG, "pista.dsc")).read()
for m in re.finditer(r"^\s*(\w+)\|(pistaPkg/\S+\.inf)", dsc, re.M):
    need(os.path.join(PKG, os.path.relpath(m.group(2), "pistaPkg")), m.group(2))

# Stack base consistency: pista.dsc <-> MemoryMapLib.c
memmap = open(os.path.join(PKG, "Library/MemoryMapLib/MemoryMapLib.c")).read()
m_dsc_stack = re.search(r"PcdCPUCoresStackBase\|(0x[0-9A-Fa-f]+)", dsc)
m_map_stack = re.search(r'"UEFI_Stack"\s*,\s*(0x[0-9A-Fa-f]+)', memmap)
if m_dsc_stack and m_map_stack:
    if int(m_dsc_stack.group(1), 16) != int(m_map_stack.group(1), 16):
        errors.append(
            f"栈基址不一致: pista.dsc {m_dsc_stack.group(1)} != MemoryMapLib {m_map_stack.group(1)}"
        )

# FDF includes & FD size vs pista.toml
fdf = open(os.path.join(PKG, "pista.fdf")).read()
for m in re.finditer(r"!include\s+(\S+)", fdf):
    rel = m.group(1)
    if rel.startswith("Include/"):
        need(os.path.join(PKG, rel), rel)
need(os.path.join(PKG, "FdtBlob/sm8750-realme-pista.dtb"), "FdtBlob dtb")

toml_path = os.path.join(OV, "Resources/Configs/pista.toml")
if os.path.isfile(toml_path):
    toml = open(toml_path).read()
    m_sz = re.search(r"^size\s*=\s*(0x[0-9A-Fa-f]+)", toml, re.M)
    m_fv = re.search(r"DEFINE\s+MAIN_FV_SIZE\s*=\s*(0x[0-9A-Fa-f]+)", fdf)
    if not m_sz:
        errors.append("pista.toml: 缺 [uefi_fd] size")
    elif m_fv and int(m_sz.group(1), 16) != int(m_fv.group(1), 16):
        errors.append(f"主 FD 尺寸不匹配: fdf MAIN={m_fv.group(1)} != toml size={m_sz.group(1)}")
    if 'kernel_compression = "gzip"' in toml:
        errors.append('pista.toml: kernel_compression="gzip" 会导致 pista ABL 卡第一屏，必须用 "none"')

# BootShim sanity
shim_path = os.path.join(OV, "BootShim/BootShim.S")
if os.path.isfile(shim_path):
    shim = open(shim_path).read()
    if "0x2FFF0" in shim:
        errors.append("BootShim.S 含错误偏移 0x2FFF0（会破坏 FVMAIN_COMPACT）")
    if re.search(r"^\s*\.quad\s+FD_BASE\b", shim, re.M):
        errors.append("BootShim.S: text_offset 不能设为 FD_BASE（pista ABL 需 .quad 0）")

# DTB sanity
dtb = os.path.join(OV, "Resources/DTBs/pista.dtb")
if os.path.isfile(dtb):
    if open(dtb, "rb").read(4) != b"\xd0\x0d\xfe\xed":
        errors.append("pista.dtb is not an FDT blob")

# Silicium 二进制补丁护栏：只要 DXE.inc 启用了这 9 个高通/OPLUS 驱动，
# 它们的 .inf 必须指向对应的 *.patched.efi（未打补丁原版在 Mu 下会卡死/无块设备）。
PATCHED_REQUIRED = (
    "PmicDxe",
    "SPMI",
    "ClockDxe",
    "TzDxeLA",
    "UFSDxe",
    "ButtonsDxe",
    "QcomChargerDxeLA",
    "UsbConfigDxe",
    "UsbMsdDxe",
)
DXE_INC = os.path.join(PKG, "Include/DXE.inc")
if os.path.isfile(DXE_INC):
    inc = open(DXE_INC).read()
    for name in PATCHED_REQUIRED:
        if re.search(rf"^\s*INF\s+\S*/{name}/{name}\.inf\s*$", inc, re.M):
            inf_p = os.path.join(BIN, "QcomPkg/Drivers", name, f"{name}.inf")
            if os.path.isfile(inf_p):
                body = open(inf_p).read()
                if f"PE32|{name}.patched.efi|*" not in body:
                    errors.append(
                        f"{name}.inf 未指向 {name}.patched.efi（跑 python3 tools/patch_drivers.py）"
                    )
    if "SimpleFbDxe" not in inc and "DisplayDxe" not in inc:
        errors.append("Include/DXE.inc 缺少显示驱动")

# Windows ACPI 启动路径（PistaAcpi）：表与 AML 由 tools/build_acpi.py 生成后随仓库提交
for f in ("Acpi/DSDT.asl", "Acpi/DSDT.aml",
          "Application/PistaAcpi/PistaAcpi.c",
          "Application/PistaAcpi/PistaAcpi.inf",
          "Application/PistaAcpi/AcpiTables.h"):
    need(os.path.join(PKG, f), f)

PISTA_ACPI_INF = "pistaPkg/Application/PistaAcpi/PistaAcpi.inf"
inc_dxe = open(os.path.join(PKG, "Include/DXE.inc")).read()
if PISTA_ACPI_INF not in inc_dxe:
    errors.append(f"Include/DXE.inc: 未引用 {PISTA_ACPI_INF}")
if PISTA_ACPI_INF not in dsc:
    errors.append(f"pista.dsc: 未声明 {PISTA_ACPI_INF}")

acpi_hdr = os.path.join(PKG, "Application/PistaAcpi/AcpiTables.h")
if os.path.isfile(acpi_hdr):
    hdr = open(acpi_hdr).read()
    for arr in ("mPistaFadt", "mPistaMadt", "mPistaGtdt", "mPistaDsdt"):
        if f"STATIC UINT8 {arr}[]" not in hdr:
            errors.append(f"AcpiTables.h: 缺少 {arr}（运行 tools/build_acpi.py 重新生成）")
    if "PISTA_FADT_OFFSET_DSDT" not in hdr:
        errors.append("AcpiTables.h: 缺少 FADT patch 偏移定义")

# 启动菜单里的 GUID 必须和 PistaAcpi.inf 一致，否则菜单项指向不存在的应用
acpi_inf = os.path.join(PKG, "Application/PistaAcpi/PistaAcpi.inf")
if os.path.isfile(acpi_inf):
    m = re.search(r"FILE_GUID\s*=\s*([0-9A-Fa-f-]{36})", open(acpi_inf).read())
    bootopts = os.path.join(PKG, "Library/PlatformBootOptionsLib/PlatformBootOptions.c")
    if m and os.path.isfile(bootopts):
        g = m.group(1).split("-")
        probe = f"0x{g[0]}, 0x{g[1]}, 0x{g[2]}"
        if probe.lower() not in open(bootopts).read().lower():
            errors.append(f"PlatformBootOptions.c: 未找到 PistaAcpi GUID {probe}")

# Windows-only OTG lifecycle and transport must be present but opt-in.
OTG_INF = "pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf"
for f in ("Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.c",
          "Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf",
          "Drivers/PistaUsbOtgDxe/Glink.h",
          "Application/PistaAcpi/PistaUsbOtg.c",
          "Application/PistaAcpi/PistaUsbOtg.h"):
    need(os.path.join(PKG, f), f)
if OTG_INF not in dsc or OTG_INF not in inc_dxe:
    errors.append("PistaUsbOtgDxe: 缺少 DSC/FV 接线")
otg_inf = os.path.join(PKG, "Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf")
if os.path.isfile(otg_inf):
    body = open(otg_inf).read()
    if not re.search(r"\[Depex\]\s*FALSE\s*(?:$|\[)", body):
        errors.append("PistaUsbOtgDxe: 必须 Depex FALSE，仅 Windows 入口按需加载")
if not re.search(r"^\s*INF\s+Binaries/pista/\S*/GlinkDxe/GlinkDxe\.inf", inc_dxe, re.M):
    errors.append("GlinkDxe: 必须全局派发，PmicGlinkDxe/OTG 依赖其协议")

# 可选：若启用了内嵌内核负载，额外校验 Payload
if re.search(r"USE_KERNEL_PAYLOAD\s*=\s*1", dsc):
    for f in ("Payload/linux-kernel.lzma", "Payload/linux-dtb.bin"):
        need(os.path.join(PKG, f), f)

print(f"checked: {len(errors)} errors, {len(warns)} warnings")
for e in errors:
    print("  ERROR", e)
for w in warns:
    print("  WARN ", w)
sys.exit(1 if errors else 0)
