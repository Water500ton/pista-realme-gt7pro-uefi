#
# pista DXE list - aligned 1:1 with Mu-Silicium paganiPkg (SM8750 / OPLUS)
# 9 Qualcomm/OPLUS drivers use Silicium *.patched.efi (see tools/patch_drivers.py)
#

  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

  INF Binaries/pista/QcomPkg/Drivers/EnvDxeEnhanced/EnvDxeEnhanced.inf

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/ShmBridgeDxeLA/ShmBridgeDxeLA.inf
  INF Binaries/pista/QcomPkg/Drivers/ScmDxeCompat/ScmDxeCompat.inf
  INF Binaries/pista/QcomPkg/Drivers/TzDxeLA/TzDxeLA.inf

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/ChipInfo/ChipInfo.inf
  INF Binaries/pista/QcomPkg/Drivers/PlatformInfoDxeDriver/PlatformInfoDxeDriver.inf
  INF Binaries/pista/QcomPkg/Drivers/DALSys/DALSys.inf
  INF Binaries/pista/QcomPkg/Drivers/HALIOMMU/HALIOMMU.inf
  INF Binaries/pista/QcomPkg/Drivers/HWIODxeDriver/HWIODxeDriver.inf
  INF Binaries/pista/QcomPkg/Drivers/I2C/I2C.inf
  INF Binaries/pista/QcomPkg/Drivers/DALTLMM/DALTLMM.inf
  INF Binaries/pista/QcomPkg/Drivers/Qup/Qup.inf
  INF Binaries/pista/QcomPkg/Drivers/PmicDxe/PmicDxe.inf

  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/DiskIoDxe/DiskIoDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/PartitionDxe/PartitionDxe.inf

  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/MailboxDxe/MailboxDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/QcomScmiDxe/QcomScmiDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/SPMI/SPMI.inf
  INF Binaries/pista/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/RscDxe/RscDxe.inf

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/pista/QcomPkg/Drivers/CPRDxe/CPRDxe.inf
!endif
  #INF Binaries/pista/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/SPI/SPI.inf
  #INF Binaries/pista/QcomPkg/Drivers/SdccDxe/SdccDxe.inf  # pista 无 SD 卡槽，SdCardInit 会卡死
  INF Binaries/pista/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF Binaries/pista/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  INF Binaries/pista/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/GlinkDxe/GlinkDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/OplusProject/OplusProject.inf
  INF Binaries/pista/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/QcomChargerDxeLA/QcomChargerDxeLA.inf
  INF Binaries/pista/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/pista/QcomPkg/Drivers/XhciPciEmulation/XhciPciEmulation.inf
  INF Binaries/pista/QcomPkg/Drivers/XhciDxe/XhciDxe.inf

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

  INF Binaries/pista/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/RngDxe/RngDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/pista/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf

  INF ShellPkg/Application/Shell/Shell.inf
  INF pistaPkg/Application/AndroidBoot/AndroidBoot.inf
  INF pistaPkg/Application/EspLinuxBoot/EspLinuxBoot.inf
  INF pistaPkg/Application/PistaAcpi/PistaAcpi.inf
  # Windows-only OTG driver has Depex FALSE; its client loads it explicitly.
  INF pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.inf
