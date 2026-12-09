/** @file
  PistaUsbBlk - Expose a Linux PC raw disk image over the standard USB-C cable
  as a standard UEFI EFI_BLOCK_IO_PROTOCOL device using Qualcomm UsbfnDwc3Dxe.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef PISTA_USB_BLK_H_
#define PISTA_USB_BLK_H_

#include <Uefi.h>

/**
  Try to connect to tools/pista_usb_disk_server.py on the host PC over USB-C
  (VID=0x18D1 PID=0x9090). If the host responds within TimeoutMs, installs an
  EFI_BLOCK_IO_PROTOCOL + DevicePath handle and connects PartitionDxe/FatDxe
  so UEFI can boot \EFI\Microsoft\Boot\bootmgfw.efi directly from the PC image.
**/
EFI_STATUS
PistaUsbBlkStart (
  IN UINTN  TimeoutMs
  );

/**
  Called inside ExitBootServices(): cleanly drops DWC3 RUN_STOP so the Linux PC
  detects a disconnect and is ready for Windows pista_usb_disk.sys to re-attach,
  without shutting down USB clocks or PHY.
**/
VOID
PistaUsbBlkDisconnectForOs (
  VOID
  );

BOOLEAN
PistaUsbBlkIsChildHandle (
  IN EFI_HANDLE  Handle
  );

#endif /* PISTA_USB_BLK_H_ */
