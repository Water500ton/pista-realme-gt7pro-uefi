##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = pista
  PLATFORM_GUID                  = 7C4E1B62-3A8D-4F6E-9A21-5D0C7B2E9F41
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/pistaPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = pistaPkg/pista.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

  #
  # 0 = 标准 3 MB Mu-Silicium UEFI（通过 UFS/USB 启动 OS，不内嵌内核）
  #
  USE_KERNEL_PAYLOAD             = 0

  #
  # 0 = SM8750-AB
  # 1 = SM8750-3-AB
  # 2 = SM8750-AC
  #
  SOC_TYPE                       = 0

!include PakalaPkg/PakalaPkg.dsc.inc

[PcdsFixedAtBuild]
  gPcBdsPkgTokenSpaceGuid.PcdShellFile|{ 0x83, 0xA5, 0x04, 0x7C, 0x3E, 0x9E, 0x1C, 0x4F, 0xAD, 0x65, 0xE0, 0x52, 0x68, 0xD0, 0xB4, 0xD1 }
  gEfiMdePkgTokenSpaceGuid.PcdPlatformBootTimeOut|5

  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack (与 MemoryMapLib.c 的 UEFI_Stack 0xA760D000 一致)
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Realme"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"GT7 Pro"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"pista"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"RMX5010"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"RE6018L1"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1264
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2780
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

[LibraryClasses]
  #
  # UEFI Shell
  #
  ShellCommandLib|ShellPkg/Library/UefiShellCommandLib/UefiShellCommandLib.inf
  ShellLib|ShellPkg/Library/UefiShellLib/UefiShellLib.inf
  HandleParsingLib|ShellPkg/Library/UefiHandleParsingLib/UefiHandleParsingLib.inf
  SortLib|MdeModulePkg/Library/UefiSortLib/UefiSortLib.inf

  #
  # Memory Libraries
  #
  MemoryMapLib|pistaPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|pistaPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

  #
  # Pista Boot Manager & Built-in Boot Options (UEFI Shell + Mass Storage)
  #
  DeviceBootManagerLib|pistaPkg/Library/PlatformBootManagerLib/PlatformBootManagerLib.inf
  PlatformBootOptionsLib|pistaPkg/Library/PlatformBootOptionsLib/PlatformBootOptionsLib.inf

  #
  # SM8750 2-cluster Windows kernel errata patches (ACTLR_EL1 + AMCNTENSET0_EL0 + 2-cluster IRM)
  #
  ErrataPatchesLib|pistaPkg/Library/PistaErrataPatchesLib/PistaErrataPatchesLib.inf

[Components]
  #
  # ACPI Tables
  #
  #pista/AcpiTables.inf

  #
  # UEFI Shell (必须设 PcdShellLibAutoInitialize=FALSE，否则 ShellLibConstructor
  # 在 Shell 安装协议前运行导致 gEfiShellParametersProtocol==NULL 在 UefiMain 崩溃)
  #
  ShellPkg/Application/Shell/Shell.inf {
    <PcdsFixedAtBuild>
      gEfiShellPkgTokenSpaceGuid.PcdShellLibAutoInitialize|FALSE
      gEfiMdePkgTokenSpaceGuid.PcdUefiLibMaxPrintBufferSize|8000
    <LibraryClasses>
      NULL|ShellPkg/Library/UefiShellLevel2CommandsLib/UefiShellLevel2CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel1CommandsLib/UefiShellLevel1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellLevel3CommandsLib/UefiShellLevel3CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDriver1CommandsLib/UefiShellDriver1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellInstall1CommandsLib/UefiShellInstall1CommandsLib.inf
      NULL|ShellPkg/Library/UefiShellDebug1CommandsLib/UefiShellDebug1CommandsLib.inf
      BcfgCommandLib|ShellPkg/Library/UefiShellBcfgCommandLib/UefiShellBcfgCommandLib.inf
  }

  #
  # Built-in ESP Linux EFI stub loader (\boot\Image.efi + initrd.img + pista.dtb)
  #
  pistaPkg/Application/EspLinuxBoot/EspLinuxBoot.inf

  #
  # Built-in Android Boot (no slot switch; reuses ABL live FDT + initrd/bootconfig)
  #
  pistaPkg/Application/AndroidBoot/AndroidBoot.inf

  #
  # Windows on ARM boot path: installs the minimal ACPI table set, then boots
  # \EFI\Microsoft\Boot\bootmgfw.efi.  See docs/11-ACPI与Windows.md.
  #
  pistaPkg/Application/PistaAcpi/PistaAcpi.inf

  # Depex FALSE: explicitly loaded by the Windows entry, never dispatched here.
  pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf
