#!/usr/bin/env python3
"""Generate the Mu-Silicium device port overlay for realme GT7 Pro (pista).

Inputs (already produced by the other tools):
  out/pista_binaries/Binaries/pista/...   extracted stock UEFI drivers
  out/pista_binaries/rawfiles/...         panel XML / cfg / boot logo
  out/pista.dtb / out/pista.dts           merged board DTB

Output: overlay/ with
  Platforms/Realme/pistaPkg/{pista.dsc,pista.fdf,pista.dec,Include,Library}
  Resources/Configs/pista.toml
  Resources/DTBs/pista.dtb, pista.dts
  Binaries/pista/...

Usage: make_port.py [--root .]
"""
import argparse
import os
import shutil
import uuid

UUID_NS = uuid.UUID("6ba7b812-9dad-11d1-80b4-00c04fd430c8")

PLATFORM_GUID = "7C4E1B62-3A8D-4F6E-9A21-5D0C7B2E9F41"
FD_GUID = "CD8D4C84-20AD-4073-8A28-3400FAE05941"

SRC = "src"
BIN = "bin"
RAW = "raw"

DISPLAY_BLOCK = [
    (RAW, "!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1\n"
          "  INF Binaries/pista/QcomPkg/Drivers/CPRDxe/CPRDxe.inf\n"
          "!endif"),
    (RAW, "!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1\n"
          "  INF Binaries/pista/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf\n"
          "!else\n"
          "  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf\n"
          "!endif"),
]

APRIORI = [
    (SRC, "MdeModulePkg/Core/Dxe/DxeMain.inf"),
    (SRC, "MdeModulePkg/Universal/PCD/Dxe/Pcd.inf"),
    (SRC, "QcomPkg/Drivers/IortDtDxe/IortDtDxe.inf"),
    (BIN, "EnvDxeEnhanced"),
    (SRC, "MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf"),
    (SRC, "ArmPkg/Drivers/CpuDxe/CpuDxe.inf"),
    (SRC, "ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf"),
    (SRC, "EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf"),
    (SRC, "ArmPkg/Drivers/TimerDxe/TimerDxe.inf"),
    (BIN, "SmemDxe"),
    (BIN, "DALSys"),
    (BIN, "HWIODxeDriver"),
    (BIN, "ChipInfo"),
    (BIN, "PlatformInfoDxeDriver"),
    (BIN, "HALIOMMU"),
    (BIN, "ULogDxe"),
    (BIN, "IPCCDxe"),
    (BIN, "CmdDbDxe"),
    (BIN, "PwrUtilsDxe"),
    (BIN, "NpaDxe"),
    (BIN, "RpmhDxe"),
    (BIN, "MailboxDxe"),
    (BIN, "QcomScmiDxe"),
    (BIN, "VcsDxe"),
    (BIN, "ClockDxe"),
    (BIN, "ICBDxe"),
    (BIN, "ShmBridgeDxeLA"),
    (BIN, "ScmDxeCompat"),
    (BIN, "DALTLMM"),
    (BIN, "Qup"),
    (BIN, "I2C"),
    (BIN, "SPMI"),
    (SRC, "MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf"),
    (BIN, "PmicDxe"),
    (SRC, "MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf"),
    (BIN, "SdccDxe"),
    (BIN, "UFSDxe"),
    (SRC, "FatPkg/EnhancedFatDxe/Fat.inf"),
    (BIN, "TzDxeLA"),
    (SRC, "MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf"),
    (BIN, "DDRInfoDxe"),
    (BIN, "OplusProject"),
    (BIN, "FeatureEnablerDxe"),
    (BIN, "PILProxyDxe"),
    (BIN, "PILDxe"),
    (BIN, "SPSSDxe"),
    (BIN, "GlinkDxe"),
    (SRC, "MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf"),
    (SRC, "MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf"),
    (SRC, "EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf"),
    (SRC, "EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/PrintDxe/PrintDxe.inf"),
    (SRC, "MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf"),
    (SRC, "MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf"),
    (SRC, "MdeModulePkg/Universal/BdsDxe/BdsDxe.inf"),
    (BIN, "SPI"),
    (BIN, "PmicGlinkDxe"),
    (BIN, "UsbPwrCtrlDxe"),
    (BIN, "QcomChargerDxeLA"),
    (BIN, "ChargerExDxe"),
    (BIN, "UsbfnDwc3Dxe"),
]

DXE = [
    (SRC, "MdeModulePkg/Core/Dxe/DxeMain.inf"),
    (SRC, "MdeModulePkg/Universal/PCD/Dxe/Pcd.inf"),
    (BIN, "EnvDxeEnhanced"),
    (SRC, "MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf"),
    (SRC, "ArmPkg/Drivers/CpuDxe/CpuDxe.inf"),
    (SRC, "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf"),
    (BIN, "ShmBridgeDxeLA"),
    (BIN, "ScmDxeCompat"),
    (BIN, "TzDxeLA"),
    (SRC, "MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf"),
    (SRC, "MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf"),
    (SRC, "EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf"),
    (SRC, "MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf"),
    (SRC, "EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf"),
    (SRC, "EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf"),
    (SRC, "MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf"),
    (SRC, "ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf"),
    (SRC, "ArmPkg/Drivers/TimerDxe/TimerDxe.inf"),
    (BIN, "ChipInfo"),
    (BIN, "PlatformInfoDxeDriver"),
    (BIN, "DALSys"),
    (BIN, "HALIOMMU"),
    (BIN, "HWIODxeDriver"),
    (BIN, "I2C"),
    (BIN, "DALTLMM"),
    (BIN, "Qup"),
    (BIN, "PmicDxe"),
    (SRC, "MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf"),
    (SRC, "FatPkg/EnhancedFatDxe/Fat.inf"),
    (SRC, "MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf"),
    (BIN, "UFSDxe"),
    (BIN, "CmdDbDxe"),
    (BIN, "PwrUtilsDxe"),
    (BIN, "RpmhDxe"),
    (BIN, "NpaDxe"),
    (BIN, "ULogDxe"),
    (BIN, "MailboxDxe"),
    (BIN, "QcomScmiDxe"),
    (BIN, "VcsDxe"),
    (BIN, "ClockDxe"),
    (BIN, "SPMI"),
    (BIN, "ICBDxe"),
    (BIN, "SmemDxe"),
    (SRC, "MdeModulePkg/Universal/BdsDxe/BdsDxe.inf"),
    (BIN, "RscDxe"),
    (SRC, "EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf"),
    (SRC, "MdeModulePkg/Universal/PrintDxe/PrintDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf"),
    (SRC, "MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf"),
    (BIN, "SPI"),
    (BIN, "SdccDxe"),
    (BIN, "FeatureEnablerDxe"),
    *DISPLAY_BLOCK,
    (BIN, "ButtonsDxe"),
    (BIN, "DDRInfoDxe"),
    (BIN, "OplusProject"),
    (BIN, "PILProxyDxe"),
    (BIN, "PILDxe"),
    (BIN, "SPSSDxe"),
    (BIN, "GlinkDxe"),
    (BIN, "PmicGlinkDxe"),
    (BIN, "UsbPwrCtrlDxe"),
    (BIN, "QcomChargerDxeLA"),
    (BIN, "ChargerExDxe"),
    (BIN, "UsbfnDwc3Dxe"),
    # --- optional OPLUS extras, enabled after the first successful boot ---
    (BIN, "OplusStorageDxe"),
    (BIN, "OplusSecurityDxe"),
    (BIN, "OplusS4ResetDxe"),
    (BIN, "OplusVibrDxe"),
    (BIN, "OplusFpga"),
    (BIN, "PhoenixDxe"),
    (BIN, "QRKSDxe"),
    (BIN, "OplusOrdump"),
    (BIN, "OGaugeAuthDxe"),
    (BIN, "SecRSADxe"),
    (BIN, "ASN1X509Dxe"),
    (BIN, "RngDxe"),
    (BIN, "TsensDxe"),
    (BIN, "CalibrationDxe"),
    (BIN, "QcomWDogDxe"),
    (BIN, "PsStateDxe"),
    (BIN, "VerifiedBootDxe"),
    (BIN, "FontDxe"),
    (BIN, "FvSimpleFileSystem"),
    (BIN, "FvDxe"),
    (BIN, "RmVmDxe"),
    (BIN, "ParserDxe"),
    (BIN, "SerialPortDxe"),
    (BIN, "UCDxe"),
    (BIN, "UsbConfigDxe"),
    (BIN, "UsbDeviceDxe"),
    (BIN, "UsbInitDxe"),
    (BIN, "XhciDxe"),
    (BIN, "UsbBusDxe"),
    (BIN, "UsbKbDxe"),
    (BIN, "UsbMassStorageDxe"),
    (BIN, "UsbMsdDxe"),
]


def load_inventory(root, src="out/pista_binaries"):
    inv = {}
    path = os.path.join(root, src, "inventory.tsv")
    with open(path) as fh:
        next(fh)
        for line in fh:
            name = line.split("\t")[0]
            inv[name] = True
    return inv


def bin_inf(name):
    return f"Binaries/pista/QcomPkg/Drivers/{name}/{name}.inf"


def gen_inc(entries, inv, title):
    out = [f"#\n# {title} - generated by make_port.py\n#\n"]
    for kind, path in entries:
        if kind == SRC:
            out.append(f"  INF {path}")
        elif kind == RAW:
            out.append(path)
        else:
            if path in inv:
                out.append(f"  INF {bin_inf(path)}")
            else:
                out.append(f"  # MISSING: {path} (not present in stock uefi.img)")
    return "\n".join(out) + "\n"


def gen_raw_inc(root, inv_payloads):
    out = ["#\n# RAW payloads (panel XML / cfg / logo) - generated by make_port.py\n#\n"]
    keep = ["SecParti.cfg", "BDS_Menu.cfg", "logo1.bmp"]
    keep += sorted(p for p in inv_payloads if p.startswith("Panel_AB849"))
    keep += sorted(p for p in inv_payloads if p.startswith("sprconfig_dsi_panel_AB849"))
    for name in keep:
        if name not in inv_payloads:
            continue
        guid = str(uuid.uuid5(UUID_NS, "pista/raw/" + name)).upper()
        out.append(f'  FILE FREEFORM = {guid} {{')
        out.append(f'    SECTION UI = "{name}"')
        out.append(f"    SECTION RAW = Binaries/pista/RawFiles/{name}")
        out.append("  }\n")
    return "\n".join(out)


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as fh:
        fh.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=".")
    ap.add_argument("--binaries", default="out/pista_binaries_ota",
                    help="extraction dir used for Binaries/pista")
    ap.add_argument("--dtb", default="out/pista_stock.dtb")
    args = ap.parse_args()
    root = os.path.abspath(args.root)
    ov = os.path.join(root, "overlay")
    inv = load_inventory(root, args.binaries)
    payload_dir = os.path.join(root, args.binaries, "rawfiles")
    payloads = set(os.listdir(payload_dir))

    pkg = os.path.join(ov, "Platforms/Realme/pistaPkg")

    # ---- DSC -------------------------------------------------------------
    dsc = open(os.path.join(root, "ref/dodge.dsc")).read()
    dsc = dsc.replace("PLATFORM_NAME                  = dodge", "PLATFORM_NAME                  = pista")
    dsc = dsc.replace("PLATFORM_GUID                  = FA3B7E2A-4F73-4C78-BBF2-1D8E292FFBD7",
                      f"PLATFORM_GUID                  = {PLATFORM_GUID}")
    dsc = dsc.replace("OUTPUT_DIRECTORY               = Build/dodgePkg", "OUTPUT_DIRECTORY               = Build/pistaPkg")
    dsc = dsc.replace("FLASH_DEFINITION               = dodgePkg/dodge.fdf", "FLASH_DEFINITION               = pistaPkg/pista.fdf")
    dsc = dsc.replace('"OnePlus"', '"Realme"').replace('"13"', '"GT7 Pro"')
    dsc = dsc.replace('"dodge"', '"pista"').replace('"CPH2653"', '"RMX5010"').replace('"23893"', '"RE6018L1"')
    dsc = dsc.replace("PcdFrameBufferWidth|1440", "PcdFrameBufferWidth|1264")
    dsc = dsc.replace("PcdFrameBufferHeight|3168", "PcdFrameBufferHeight|2780")
    dsc = dsc.replace("MemoryMapLib|dodgePkg/", "MemoryMapLib|pistaPkg/")
    dsc = dsc.replace("ConfigurationMapLib|dodgePkg/", "ConfigurationMapLib|pistaPkg/")
    dsc = dsc.replace("#dodge/AcpiTables.inf", "#pista/AcpiTables.inf")
    if "ShellPkg/Application/Shell/Shell.inf" not in dsc:
        dsc = dsc.rstrip() + "\n\n  #\n  # UEFI Shell\n  #\n  ShellPkg/Application/Shell/Shell.inf\n"
    write(os.path.join(pkg, "pista.dsc"), dsc)

    # ---- FDF -------------------------------------------------------------
    fdf = open(os.path.join(root, "ref/dodge.fdf")).read()
    fdf = fdf.replace("dodgePkg", "pistaPkg").replace("sm8750-oneplus-dodge.dtb",
                                                     "sm8750-realme-pista.dtb")
    fdf = fdf.replace("dodge/AcpiTables.inf", "pista/AcpiTables.inf")
    write(os.path.join(pkg, "pista.fdf"), fdf)

    # ---- DEC -------------------------------------------------------------
    write(os.path.join(pkg, "pista.dec"),
          "[Defines]\n  DEC_SPECIFICATION = 0x00010005\n"
          "  PACKAGE_NAME      = pistaPkg\n"
          f"  PACKAGE_GUID      = {PLATFORM_GUID}\n"
          "  PACKAGE_VERSION   = 0.1\n")

    # ---- INC files -------------------------------------------------------
    write(os.path.join(pkg, "Include/APRIORI.inc"),
          "APRIORI DXE {\n" + gen_inc(APRIORI, inv, "DXE APRIORI").replace("  INF", "  INF") + "}\n")
    write(os.path.join(pkg, "Include/DXE.inc"), gen_inc(DXE, inv, "DXE drivers"))
    write(os.path.join(pkg, "Include/RAW.inc"), gen_raw_inc(root, payloads))
    write(os.path.join(pkg, "Include/ACPI.inc"), "# ACPI tables are only needed for Windows; see docs/04-acpi-windows.md\n")

    # ---- DeviceBuild.py --------------------------------------------------
    dbb = open(os.path.join(root, "ref/DeviceBuild.py")).read()
    dbb = dbb.replace("Platforms/OnePlus", "Platforms/Realme")
    dbb = dbb.replace("Silicium-ACPI/Platforms/OnePlus", "Silicium-ACPI/Platforms/Realme")
    dbb = dbb.replace("dodgePkg", "pistaPkg").replace("dodge.dsc", "pista.dsc").replace("\"dodge\"", "\"pista\"")
    dbb = dbb.replace("'dodge'", "'pista'").replace("= dodge", "= pista")
    write(os.path.join(pkg, "DeviceBuild.py"), dbb)

    # ---- Libraries -------------------------------------------------------
    for lib, fname in (("MemoryMapLib", "MemoryMapLib"), ("ConfigurationMapLib", "ConfigurationMapLib")):
        src_c = open(os.path.join(root, "ref", fname + ".c")).read()
        write(os.path.join(pkg, "Library", lib, fname + ".c"), src_c)
        inf = f"""[Defines]
  INF_VERSION                    = 0x00010005
  BASE_NAME                      = {fname}
  FILE_GUID                      = {str(uuid.uuid5(UUID_NS, 'pista/lib/' + lib)).upper()}
  MODULE_TYPE                    = BASE
  VERSION_STRING                 = 1.0
  LIBRARY_CLASS                  = {lib}

[Sources]
  {fname}.c

[Packages]
  MdePkg/MdePkg.dec
  MdeModulePkg/MdeModulePkg.dec
  ArmPkg/ArmPkg.dec
  SiliciumPkg/SiliciumPkg.dec
  QcomPkg/QcomPkg.dec
"""
        write(os.path.join(pkg, "Library", lib, fname + ".inf"), inf)

    # ---- Config + DTB ----------------------------------------------------
    toml = open(os.path.join(root, "ref/dodge.toml")).read()
    write(os.path.join(ov, "Resources/Configs/pista.toml"), toml)
    dtb_src = os.path.join(root, args.dtb)
    dts_src = dtb_src[:-4] + ".dts" if dtb_src.endswith(".dtb") else ""
    os.makedirs(os.path.join(ov, "Resources/DTBs"), exist_ok=True)
    if os.path.isfile(dtb_src):
        shutil.copy(dtb_src, os.path.join(ov, "Resources/DTBs/pista.dtb"))
        os.makedirs(os.path.join(pkg, "FdtBlob"), exist_ok=True)
        shutil.copy(dtb_src, os.path.join(pkg, "FdtBlob/sm8750-realme-pista.dtb"))
    if os.path.isfile(dts_src):
        shutil.copy(dts_src, os.path.join(ov, "Resources/DTBs/pista.dts"))

    # ---- Binaries --------------------------------------------------------
    dst_bin = os.path.join(ov, "Binaries/pista")
    if os.path.isdir(dst_bin):
        shutil.rmtree(dst_bin)
    shutil.copytree(os.path.join(root, args.binaries, "Binaries/pista"), dst_bin)
    dst_raw = os.path.join(dst_bin, "RawFiles")
    os.makedirs(dst_raw, exist_ok=True)
    for name in os.listdir(payload_dir):
        shutil.copy(os.path.join(payload_dir, name), os.path.join(dst_raw, name))

    # ---- validation ------------------------------------------------------
    missing = [p for k, p in APRIORI + DXE if k == BIN and p not in inv]
    print(f"overlay written: {ov}")
    print(f"drivers available: {len(inv)}  missing references: {len(missing)}")
    for m in missing:
        print("  MISSING", m)


if __name__ == "__main__":
    main()
