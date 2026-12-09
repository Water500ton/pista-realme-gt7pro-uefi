/** @file
  PistaAcpi - install a minimal Windows-on-ARM ACPI table set, then boot Windows.

  The stock pista UEFI publishes a device tree (gFdtTableGuid) for Linux and
  Android.  Windows on ARM cannot consume a device tree: it needs an ACPI RSDP
  in the EFI System Table configuration table.  This application builds that
  table set at runtime and installs it *only* on this boot path, so the default
  Android boot and the ESP Linux boot keep using the DT and are unaffected.

  Tables installed here (see tools/build_acpi.py for the generator):
    DSDT  - 8 x ACPI0007 processor devices, _UID 0..7
    FADT  - hardware-reduced ACPI, PSCI over SMC, tablet profile
    MADT  - GICv3 distributor + one GICC (with redistributor base) per CPU
    GTDT  - architected timer PPIs 29/30/27/26
    RSDT/XSDT/RSDP - linked at runtime from the four tables above

  Intentionally absent: SPCR/DBG2 (GENI UART is not 16550), IORT/MCFG
  (no Windows SMMU/PCIe contract yet), PPTT/CSRT, and every peripheral device.
  See docs/11-ACPI与Windows.md.

  Copyright (c) 2026, pista UEFI contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <PiDxe.h>

#include <Guid/Acpi.h>
#include <Guid/EventGroup.h>
#include <Guid/HobList.h>
#include <Pi/PiBootMode.h>
#include <Pi/PiHob.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/SimpleFileSystem.h>
#include <Protocol/EFIClock.h>

#include "AcpiTables.h"
#include "PistaAdspBoot.h"
#include "PistaUsbOtg.h"
#include "PistaUsbBlk.h"
#include "Pcie0.h"

#define PISTA_WINDOWS_LOADER  L"\\EFI\\Microsoft\\Boot\\bootmgfw.efi"

//
// ACPI table signatures / header helpers.
//
#define PISTA_ACPI_RSDP_SIGNATURE  "RSD PTR "
#define PISTA_ACPI_RSDP_LENGTH     36
#define PISTA_ACPI_HEADER_LENGTH   36

STATIC CONST UINT8  mRsdpSignature[8] = { 'R', 'S', 'D', ' ', 'P', 'T', 'R', ' ' };

/**
  Recompute the ACPI table checksum (byte 9 of the standard header).
**/
STATIC
VOID
PistaAcpiFixChecksum (
  IN OUT UINT8  *Table
  )
{
  UINT32  Length;
  UINT32  Index;
  UINT8   Sum;

  CopyMem (&Length, Table + 4, sizeof (Length));
  Table[9] = 0;
  Sum      = 0;
  for (Index = 0; Index < Length; Index++) {
    Sum = (UINT8)(Sum + Table[Index]);
  }

  Table[9] = (UINT8)(0x100 - Sum);
}

/**
  Fill in a standard ACPI description header.
**/
STATIC
VOID
PistaAcpiInitHeader (
  OUT UINT8   *Table,
  IN  UINT32  Length,
  IN  UINT8   Revision,
  IN  CONST CHAR8  *Signature
  )
{
  CopyMem (Table, Signature, 4);
  CopyMem (Table + 4, &Length, sizeof (Length));
  Table[8]  = Revision;
  Table[9]  = 0;
  CopyMem (Table + 10, "REALME", 6);
  CopyMem (Table + 16, "PISTA001", 8);
  ZeroMem (Table + 24, 8);            // OEM revision + creator id/revision
  CopyMem (Table + 28, "PIST", 4);
  Table[32] = 1;
}

/**
  Round an offset up to the next 16 byte boundary (RSDP alignment requirement).
**/
STATIC
UINTN
PistaAlign16 (
  IN UINTN  Offset
  )
{
  return (Offset + 15) & ~(UINTN)15;
}

/**
  Keep a diagnostic on screen: wait for any key (power button works - ButtonsDxe
  maps it to Enter) or give up after TimeoutSeconds so an unattended boot still
  recovers.
**/
STATIC
VOID
PistaPause (
  IN CONST CHAR16  *Prompt,
  IN UINTN         TimeoutSeconds
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Timer;
  EFI_EVENT   Events[2];
  UINTN       Index;
  EFI_INPUT_KEY Key;

  if ((gST->ConIn == NULL) || (Prompt == NULL)) {
    return;
  }

  Print (L"%s", Prompt);

  Status = gBS->CreateEvent (EVT_TIMER, 0, NULL, NULL, &Timer);
  if (EFI_ERROR (Status)) {
    return;
  }

  gBS->SetTimer (Timer, TimerRelative, (UINT64)TimeoutSeconds * 10000000ULL);
  Events[0] = gST->ConIn->WaitForKey;
  Events[1] = Timer;
  Status    = gBS->WaitForEvent (2, Events, &Index);
  if (!EFI_ERROR (Status) && (Index == 0)) {
    gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
  }

  gBS->CloseEvent (Timer);
  Print (L"\n");
}

STATIC
UINT32
PistaGicrAffinity (
  IN UINTN  FrameBase
  );

/**
  Verify one table: signature, declared length and checksum.
**/
STATIC
BOOLEAN
PistaTableValid (
  IN UINT8        *Table,
  IN CONST CHAR8  *Signature
  )
{
  UINT32  Length;
  UINT32  Index;
  UINT8   Sum;

  if (CompareMem (Table, Signature, 4) != 0) {
    return FALSE;
  }

  CopyMem (&Length, Table + 4, sizeof (Length));
  if ((Length < PISTA_ACPI_HEADER_LENGTH) || (Length > 0x10000)) {
    return FALSE;
  }

  for (Index = 0, Sum = 0; Index < Length; Index++) {
    Sum = (UINT8)(Sum + Table[Index]);
  }

  return (BOOLEAN)(Sum == 0);
}

/**
  Walk the installed RSDP/XSDT/FADT and print what is actually in memory, so a
  hardware run proves the tables are self-consistent even before Windows exists.
  Returns TRUE when everything checks out.
**/
STATIC
BOOLEAN
PistaSelfCheck (
  IN UINT8  *Rsdp
  )
{
  BOOLEAN  Ok;
  UINT8    Sum;
  UINT32   Index;
  UINT32   RsdtLength;
  UINT32   XsdtLength;
  UINT32   Value32;
  UINT64   Entry;
  UINT64   DsdtPtr;
  UINT64   XDsdtPtr;
  UINT32   GiccCount;
  UINT32   GicrMismatch;
  UINT8    *Table;
  UINT8    *Dsdt;

  Ok = TRUE;

  //
  // RSDP: both the ACPI 1.0 (first 20 bytes) and the extended checksum.
  //
  if (CompareMem (Rsdp, PISTA_ACPI_RSDP_SIGNATURE, 8) != 0) {
    Print (L"PistaAcpi: self-test FAIL - RSDP signature\n");
    return FALSE;
  }

  for (Index = 0, Sum = 0; Index < 20; Index++) {
    Sum = (UINT8)(Sum + Rsdp[Index]);
  }

  if (Sum != 0) {
    Print (L"PistaAcpi: self-test FAIL - RSDP checksum\n");
    return FALSE;
  }

  for (Index = 0, Sum = 0; Index < PISTA_ACPI_RSDP_LENGTH; Index++) {
    Sum = (UINT8)(Sum + Rsdp[Index]);
  }

  if (Sum != 0) {
    Print (L"PistaAcpi: self-test FAIL - RSDP extended checksum\n");
    return FALSE;
  }

  Print (L"PistaAcpi: self-test: RSDP rev %d, both checksums ok\n", Rsdp[15]);

  //
  // XSDT / RSDT headers and entry count.
  //
  CopyMem (&Value32, Rsdp + 16, sizeof (Value32));
  Table = (UINT8 *)(UINTN)Value32;
  Ok    = (BOOLEAN)(Ok && PistaTableValid (Table, "RSDT"));
  CopyMem (&RsdtLength, Table + 4, sizeof (RsdtLength));

  CopyMem (&Entry, Rsdp + 24, sizeof (Entry));
  Table = (UINT8 *)(UINTN)Entry;
  Ok    = (BOOLEAN)(Ok && PistaTableValid (Table, "XSDT"));
  CopyMem (&XsdtLength, Table + 4, sizeof (XsdtLength));

  if (!Ok) {
    Print (L"PistaAcpi: self-test FAIL - RSDT/XSDT\n");
    return FALSE;
  }

  Print (
    L"PistaAcpi: self-test: XSDT ok, %d entries (RSDT %d)\n",
    (XsdtLength - PISTA_ACPI_HEADER_LENGTH) / sizeof (UINT64),
    (RsdtLength - PISTA_ACPI_HEADER_LENGTH) / sizeof (UINT32)
    );

  //
  // Every linked table must validate, and FADT must point at the DSDT.
  //
  Dsdt        = NULL;
  DsdtPtr     = 0;
  XDsdtPtr    = 0;
  GiccCount   = 0;
  GicrMismatch = 0;

  for (Index = 0; Index < PISTA_ACPI_LINKED_TABLES; Index++) {
    CopyMem (&Entry, Table + PISTA_ACPI_HEADER_LENGTH + Index * sizeof (Entry), sizeof (Entry));
    if (Entry == 0) {
      Print (L"PistaAcpi: self-test FAIL - XSDT entry %d is NULL\n", Index);
      return FALSE;
    }

    if (!PistaTableValid ((UINT8 *)(UINTN)Entry, "FACP") &&
        !PistaTableValid ((UINT8 *)(UINTN)Entry, "APIC") &&
        !PistaTableValid ((UINT8 *)(UINTN)Entry, "GTDT") &&
        !PistaTableValid ((UINT8 *)(UINTN)Entry, "PPTT"))
    {
      Print (L"PistaAcpi: self-test FAIL - bad table at XSDT entry %d\n", Index);
      return FALSE;
    }

    if (PistaTableValid ((UINT8 *)(UINTN)Entry, "FACP")) {
      CopyMem (&Value32, (UINT8 *)(UINTN)Entry + PISTA_FADT_OFFSET_DSDT, sizeof (Value32));
      DsdtPtr = Value32;
      CopyMem (&XDsdtPtr, (UINT8 *)(UINTN)Entry + PISTA_FADT_OFFSET_X_DSDT, sizeof (XDsdtPtr));
      if (XDsdtPtr != 0) {
        Dsdt = (UINT8 *)(UINTN)XDsdtPtr;
      }
    }

    if (PistaTableValid ((UINT8 *)(UINTN)Entry, "APIC")) {
      UINT8  *Madt = (UINT8 *)(UINTN)Entry;
      UINT32  Length;
      UINT32  Offset;

      CopyMem (&Length, Madt + 4, sizeof (Length));
      for (Offset = 44; Offset + 2 <= Length; Offset += Madt[Offset + 1]) {
        if (Madt[Offset + 1] == 0) {
          break;
        }

        if (Madt[Offset] == 0x0B) {
          UINT32  Uid;
          UINT64  GicrBase;

          GiccCount++;
          CopyMem (&Uid, Madt + Offset + 8, sizeof (Uid));
          CopyMem (&GicrBase, Madt + Offset + 60, sizeof (GicrBase));
          if (Uid < PISTA_CPU_COUNT) {
            if (PistaGicrAffinity ((UINTN)GicrBase) != (UINT32)mPistaMpidr[Uid]) {
              GicrMismatch++;
            }
          } else {
            GicrMismatch++;
          }
        }
      }
    }
  }

  if ((Dsdt == NULL) || !PistaTableValid (Dsdt, "DSDT")) {
    Print (L"PistaAcpi: self-test FAIL - invalid or missing DSDT from FADT\n");
    return FALSE;
  }

  if ((DsdtPtr != (UINT64)(UINTN)Dsdt) || (XDsdtPtr != (UINT64)(UINTN)Dsdt)) {
    Print (L"PistaAcpi: self-test FAIL - FADT does not point at the DSDT\n");
    return FALSE;
  }

  Print (L"PistaAcpi: self-test: FACP(276) APIC(708) GTDT(96) DSDT ok\n");
  Print (L"PistaAcpi: self-test: FADT->DSDT wired (0x%lx), MADT GICC=%d\n", (UINT64)(UINTN)Dsdt, GiccCount);
  if (GicrMismatch != 0) {
    Print (L"PistaAcpi: self-test FAIL - %d GICC redistributor bases do not match GICR_TYPER\n", GicrMismatch);
    return FALSE;
  }

  Print (L"PistaAcpi: self-test: GICR affinity verified for all %d CPUs\n", GiccCount);
  return (BOOLEAN)(GiccCount == PISTA_CPU_COUNT);
}

#define PISTA_GICR_TYPER_REG    0x0008
/* GICR_ICFGR1 lives in the SGI_base half, 0x10000 + 0xC04. */
#define PISTA_GICR_ICFGR1_REG   0x10C04

/**
  Read the GICv3 redistributor "Affinity_Value" (GICR_TYPER bits 63:32) of one
  frame.  This is the authoritative statement of which CPU a frame belongs to.
**/
STATIC
UINT32
PistaGicrAffinity (
  IN UINTN  FrameBase
  )
{
  UINT64  Typer;

  Typer = *(volatile UINT64 *)(FrameBase + PISTA_GICR_TYPER_REG);
  return (UINT32)(Typer >> 32);
}

/**
  Re-point every MADT GICC at the redistributor frame that actually reports its
  MPIDR, instead of assuming frame index == CPU index.  Returns the number of
  CPUs that were re-pointed away from the linear layout.
**/
STATIC
UINT32
PistaFixupMadtRedistributors (
  IN OUT UINT8  *Madt
  )
{
  UINT32  Uid;
  UINT32  Frame;
  UINT32  Moved;
  UINT32  Want;
  UINT64  Found;
  UINTN   Base;
  UINT8   *Gicc;
  UINT64  Value;
  UINT64  Bases[PISTA_CPU_COUNT];

  Moved = 0;
  ZeroMem (Bases, sizeof (Bases));
  for (Uid = 0; Uid < PISTA_CPU_COUNT; Uid++) {
    Want  = (UINT32)mPistaMpidr[Uid];
    Found = 0;
    for (Frame = 0; Frame < PISTA_CPU_COUNT; Frame++) {
      Base = (UINTN)(PISTA_GICR_BASE + (UINT64)Frame * PISTA_GICR_STRIDE);
      if (PistaGicrAffinity (Base) == Want) {
        Found = (UINT64)Base;
        break;
      }
    }

    Gicc = Madt + 44 + Uid * 80;
    if (Found == 0) {
      Print (L"PistaAcpi: GICR probe: UID %d MPIDR 0x%x not found, keeping linear base\n", Uid, Want);
      continue;
    }

    CopyMem (&Value, Gicc + 60, sizeof (Value));
    if (Value != Found) {
      Moved++;
    }

    CopyMem (Gicc + 60, &Found, sizeof (Found));
    Bases[Uid] = Found;
  }

  //
  // Keep this to two lines: the phone console has very little room.
  //
  for (Uid = 0; Uid < PISTA_CPU_COUNT; Uid += 4) {
    Print (
      L"PistaAcpi: GICR[%d..%d] %08lx %08lx %08lx %08lx\n",
      Uid,
      Uid + 3,
      (UINT64)Bases[Uid],
      (UINT64)Bases[Uid + 1],
      (UINT64)Bases[Uid + 2],
      (UINT64)Bases[Uid + 3]
      );
  }

  return Moved;
}

/**
  Report the PPI trigger configuration the GIC actually has for the architected
  timer, so the GTDT "timer flags" choice can be justified (or corrected).
**/
STATIC
VOID
PistaReportTimerTriggers (
  VOID
  )
{
  UINT32  Icfgr;
  UINT32  Index;
  UINT32  Ppi;
  CHAR16  Triggers[4];

  Icfgr = *(volatile UINT32 *)((UINTN)PISTA_GICR_BASE + PISTA_GICR_ICFGR1_REG);
  for (Index = 0; Index < 4; Index++) {
    Ppi = mPistaTimerPpi[Index];
    Triggers[Index] = (CHAR16)(((Icfgr >> (2 * (Ppi - 16) + 1)) & 1) ? L'L' : L'E');
  }

  Print (
    L"PistaAcpi: timer PPI %d/%d/%d/%d = %c/%c/%c/%c  ICFGR1=0x%08x\n",
    mPistaTimerPpi[0],
    mPistaTimerPpi[1],
    mPistaTimerPpi[2],
    mPistaTimerPpi[3],
    Triggers[0],
    Triggers[1],
    Triggers[2],
    Triggers[3],
    Icfgr
    );
}

/**
  Print a one-line summary of the block devices the firmware currently exposes.
  Used as the acceptance check for USB host power: a bus-powered stick can only
  appear here when VBUS is really present.
**/
STATIC
VOID
PistaReportVolumes (
  IN CONST CHAR16  *Tag
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  UINTN       Index;
  UINT32      UsbCount;

  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiSimpleFileSystemProtocolGuid,
                   NULL,
                   &HandleCount,
                   &Handles
                   );
  if (EFI_ERROR (Status)) {
    Print (L"PistaAcpi: %s: none (%r)\n", Tag, Status);
    return;
  }

  Print (L"PistaAcpi: %s: %d volume(s):", Tag, HandleCount);
  UsbCount = 0;
  for (Index = 0; Index < HandleCount; Index++) {
    EFI_DEVICE_PATH_PROTOCOL  *VolPath;
    CHAR16                    *VolText;
    BOOLEAN                   IsUsb;

    VolPath = DevicePathFromHandle (Handles[Index]);
    VolText = (VolPath == NULL) ? NULL : ConvertDevicePathToText (VolPath, FALSE, TRUE);
    IsUsb   = (BOOLEAN)((VolText != NULL) && (StrStr (VolText, L"USB") != NULL));
    if (IsUsb) {
      UsbCount++;
    }

    Print (L" %s", IsUsb ? L"USB" : L"mmc");
    if (VolText != NULL) {
      FreePool (VolText);
    }
  }

  Print (L"  (USB=%d)\n", UsbCount);
  FreePool (Handles);
}

/**
  Walk every handle and ask the firmware to connect drivers to it again.  After
  the port is powered and switched to host mode the USB bus may already have run
  its one-shot enumeration, so this is what makes a freshly powered device show
  up without a reboot.
**/
STATIC
VOID
PistaReconnectAll (
  VOID
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles;
  UINTN       HandleCount;
  UINTN       Index;

  Handles = NULL;
  Status  = gBS->LocateHandleBuffer (AllHandles, NULL, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  for (Index = 0; Index < HandleCount; Index++) {
    gBS->ConnectController (Handles[Index], NULL, NULL, TRUE);
  }

  FreePool (Handles);
}

/**
  Locate bootmgfw.efi on any simple file system and return a loaded image.
**/
STATIC
EFI_STATUS
PistaLoadWindows (
  IN  EFI_HANDLE  ImageHandle,
  OUT EFI_HANDLE  *WindowsImage
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            HandleCount;
  UINTN                            Index;
  UINTN                            Pass;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *FileSystem;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  EFI_FILE_PROTOCOL                *WimFile;
  EFI_DEVICE_PATH_PROTOCOL         *DevicePath;

  *WindowsImage = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // Pass 0: strictly prefer the PC USB-C virtual disk (PistaUsbBlk) when online,
  //         so zero internal partitions need to be flashed or touched.
  // Pass 1: prefer a volume that has BOTH bootmgfw.efi and \sources\boot.wim
  //         (e.g. a WinPE userdata/USB partition over a small 100 MiB recovery_b ESP).
  // Pass 2: fall back to any volume with bootmgfw.efi.
  //
  for (Pass = 0; Pass < 3; Pass++) {
    for (Index = 0; Index < HandleCount; Index++) {
      if ((Pass == 0) && !PistaUsbBlkIsChildHandle (Handles[Index])) {
        continue;
      }

      Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&FileSystem);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Status = FileSystem->OpenVolume (FileSystem, &Root);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Status = Root->Open (Root, &File, (CHAR16 *)PISTA_WINDOWS_LOADER, EFI_FILE_MODE_READ, 0);
      if (EFI_ERROR (Status)) {
        Root->Close (Root);
        continue;
      }

      File->Close (File);

      if (Pass == 1) {
        Status = Root->Open (Root, &WimFile, L"\\sources\\boot.wim", EFI_FILE_MODE_READ, 0);
        if (EFI_ERROR (Status)) {
          Root->Close (Root);
          continue;
        }
        WimFile->Close (WimFile);
      }

      Root->Close (Root);

      if (Pass == 0) {
        Print (L"PistaAcpi: booting Windows from PC USB-C virtual disk\n");
      }

      //
      // Build <filesystem device path> + <file path> explicitly: LoadImage needs
      // that form, and it does not depend on the file handle carrying a device
      // path of its own.
      //
      DevicePath = FileDevicePath (Handles[Index], (CHAR16 *)PISTA_WINDOWS_LOADER);
      if (DevicePath == NULL) {
        continue;
      }

      Status = gBS->LoadImage (TRUE, ImageHandle, DevicePath, NULL, 0, WindowsImage);
      FreePool (DevicePath);
      if (!EFI_ERROR (Status)) {
        FreePool (Handles);
        return EFI_SUCCESS;
      }

      Print (L"PistaAcpi: LoadImage failed: %r\n", Status);
    }
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

/**
  Build and install RSDP/RSDT/XSDT/FADT/MADT/GTDT/DSDT.
**/
STATIC
EFI_STATUS
PistaInstallAcpiTables (
  OUT EFI_PHYSICAL_ADDRESS  *RsdpAddress
  )
{
  EFI_STATUS              Status;
  EFI_PHYSICAL_ADDRESS    Buffer;
  UINTN                   Pages;
  UINT8                   *Base;
  UINT8                   *Rsdp;
  UINT8                   *Rsdt;
  UINT8                   *Xsdt;
  UINT8                   *Fadt;
  UINT8                   *Madt;
  UINT8                   *Gtdt;
  UINT8                   *Pptt;
  UINT8                   *Dsdt;
  UINTN                   Offset;
  UINT32                  RsdtLength;
  UINT32                  XsdtLength;
  UINT32                  Index;
  UINT32                  Value32;
  UINT64                  Value64;
  UINT8                   *Linked[PISTA_ACPI_LINKED_TABLES];

  RsdtLength = PISTA_ACPI_HEADER_LENGTH + PISTA_ACPI_LINKED_TABLES * sizeof (UINT32);
  XsdtLength = PISTA_ACPI_HEADER_LENGTH + PISTA_ACPI_LINKED_TABLES * sizeof (UINT64);

  Pages = EFI_SIZE_TO_PAGES (
            PISTA_ACPI_RSDP_LENGTH + RsdtLength + XsdtLength +
            sizeof (mPistaFadt) + sizeof (mPistaMadt) + sizeof (mPistaGtdt) +
            sizeof (mPistaPptt) + sizeof (mPistaDsdt) +
            8 * 16
            );

  Buffer = 0xFFFFFFFF;
  Status = gBS->AllocatePages (AllocateMaxAddress, EfiACPIReclaimMemory, Pages, &Buffer);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Base = (UINT8 *)(UINTN)Buffer;
  ZeroMem (Base, Pages * EFI_PAGE_SIZE);

  Offset = 0;
  Rsdp   = Base + Offset;  Offset = PistaAlign16 (Offset + PISTA_ACPI_RSDP_LENGTH);
  Rsdt   = Base + Offset;  Offset = PistaAlign16 (Offset + RsdtLength);
  Xsdt   = Base + Offset;  Offset = PistaAlign16 (Offset + XsdtLength);
  Fadt   = Base + Offset;  Offset = PistaAlign16 (Offset + sizeof (mPistaFadt));
  Madt   = Base + Offset;  Offset = PistaAlign16 (Offset + sizeof (mPistaMadt));
  Gtdt   = Base + Offset;  Offset = PistaAlign16 (Offset + sizeof (mPistaGtdt));
  Pptt   = Base + Offset;  Offset = PistaAlign16 (Offset + sizeof (mPistaPptt));
  Dsdt   = Base + Offset;

  CopyMem (Fadt, mPistaFadt, sizeof (mPistaFadt));
  CopyMem (Madt, mPistaMadt, sizeof (mPistaMadt));

  //
  // Do not trust "frame index == CPU index": ask each redistributor who it is.
  //
  if (PistaFixupMadtRedistributors (Madt) != 0) {
    Print (L"PistaAcpi: MADT redistributor bases corrected from GICR_TYPER\n");
  }

  PistaAcpiFixChecksum (Madt);
  PistaReportTimerTriggers ();
  CopyMem (Gtdt, mPistaGtdt, sizeof (mPistaGtdt));
  CopyMem (Pptt, mPistaPptt, sizeof (mPistaPptt));
  CopyMem (Dsdt, mPistaDsdt, sizeof (mPistaDsdt));

  //
  // Point FADT at the DSDT and refresh its checksum.  Both the ACPI 1.0
  // (32-bit) and the ACPI 2.0+ (64-bit) fields are filled in.
  //
  Value32 = (UINT32)(UINTN)Dsdt;
  CopyMem (Fadt + PISTA_FADT_OFFSET_DSDT, &Value32, sizeof (Value32));
  Value64 = (UINT64)(UINTN)Dsdt;
  CopyMem (Fadt + PISTA_FADT_OFFSET_X_DSDT, &Value64, sizeof (Value64));
  PistaAcpiFixChecksum (Fadt);

  Linked[0] = Fadt;
  Linked[1] = Madt;
  Linked[2] = Gtdt;
  Linked[3] = Pptt;

  PistaAcpiInitHeader (Rsdt, RsdtLength, 1, "RSDT");
  PistaAcpiInitHeader (Xsdt, XsdtLength, 1, "XSDT");
  for (Index = 0; Index < PISTA_ACPI_LINKED_TABLES; Index++) {
    Value32 = (UINT32)(UINTN)Linked[Index];
    CopyMem (Rsdt + PISTA_ACPI_HEADER_LENGTH + Index * sizeof (Value32), &Value32, sizeof (Value32));
    Value64 = (UINT64)(UINTN)Linked[Index];
    CopyMem (Xsdt + PISTA_ACPI_HEADER_LENGTH + Index * sizeof (Value64), &Value64, sizeof (Value64));
  }

  PistaAcpiFixChecksum (Rsdt);
  PistaAcpiFixChecksum (Xsdt);

  //
  // RSDP (ACPI 2.0+): sig[0..7], checksum@8, oemid[9..14], revision@15,
  // RsdtAddress@16, Length@20, XsdtAddress@24, ExtChecksum@32, reserved[33..35].
  //
  CopyMem (Rsdp, mRsdpSignature, sizeof (mRsdpSignature));
  CopyMem (Rsdp + 9, "REALME", 6);
  Rsdp[15] = 2;
  Value32  = (UINT32)(UINTN)Rsdt;
  CopyMem (Rsdp + 16, &Value32, sizeof (Value32));
  Value32 = PISTA_ACPI_RSDP_LENGTH;
  CopyMem (Rsdp + 20, &Value32, sizeof (Value32));
  Value64 = (UINT64)(UINTN)Xsdt;
  CopyMem (Rsdp + 24, &Value64, sizeof (Value64));
  Rsdp[8]  = 0;
  Rsdp[32] = 0;
  ZeroMem (Rsdp + 33, 3);
  {
    UINT8  Sum;
    for (Index = 0, Sum = 0; Index < 20; Index++) {
      Sum = (UINT8)(Sum + Rsdp[Index]);
    }

    Rsdp[8] = (UINT8)(0x100 - Sum);
    for (Index = 0, Sum = 0; Index < PISTA_ACPI_RSDP_LENGTH; Index++) {
      Sum = (UINT8)(Sum + Rsdp[Index]);
    }

    Rsdp[32] = (UINT8)(0x100 - Sum);
  }

  Status = gBS->InstallConfigurationTable (&gEfiAcpi20TableGuid, Rsdp);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // The legacy ACPI 1.0 entry point gets the same RSDP: its first 20 bytes are
  // the ACPI 1.0 structure, so older consumers still work.
  //
  Status = gBS->InstallConfigurationTable (&gEfiAcpi10TableGuid, Rsdp);
  if (EFI_ERROR (Status)) {
    gBS->InstallConfigurationTable (&gEfiAcpi20TableGuid, NULL);
    return Status;
  }

  Print (
    L"PistaAcpi: installed 5 tables: FACP %d APIC %d GTDT %d PPTT %d DSDT %d bytes (RSDP 0x%lx)\n",
    (UINT32)sizeof (mPistaFadt),
    (UINT32)sizeof (mPistaMadt),
    (UINT32)sizeof (mPistaGtdt),
    (UINT32)sizeof (mPistaPptt),
    (UINT32)sizeof (mPistaDsdt),
    (UINT64)(UINTN)Rsdp
    );

  *RsdpAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)Rsdp;
  return EFI_SUCCESS;
}

STATIC EFI_RESET_SYSTEM  mOrigResetSystem = NULL;
STATIC BOOLEAN           mEbsReached      = FALSE;

STATIC
VOID
PistaRestoreResetSystem (
  VOID
  )
{
  if ((mOrigResetSystem != NULL) && (gST != NULL) && (gST->RuntimeServices != NULL)) {
    gST->RuntimeServices->ResetSystem = mOrigResetSystem;
    gST->RuntimeServices->Hdr.CRC32   = 0;
    gBS->CalculateCrc32 (
           gST->RuntimeServices,
           gST->RuntimeServices->Hdr.HeaderSize,
           &gST->RuntimeServices->Hdr.CRC32
           );
    mOrigResetSystem = NULL;
  }
}

STATIC
VOID
EFIAPI
PistaPreEbsResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  EFI_RESET_SYSTEM  Orig;

  Orig = mOrigResetSystem;
  PistaRestoreResetSystem ();
  if (!mEbsReached) {
    Print (
      L"\nPistaAcpi: === PRE-EBS ResetSystem(Type=%d, Status=%r) ===\n",
      (UINT32)ResetType,
      ResetStatus
      );
    gBS->Stall (15000000);
  }

  if (Orig != NULL) {
    Orig (ResetType, ResetStatus, DataSize, ResetData);
  }
}

STATIC
VOID
EFIAPI
PistaOnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mEbsReached = TRUE;
  PistaRestoreResetSystem ();
  PistaUsbBlkDisconnectForOs ();
  Print (L"\nPistaAcpi: === ExitBootServices() REACHED (entering Windows kernel) ===\n");
  gBS->Stall (2000000);
}

/**
  UEFI application entry point.
**/
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           WindowsImage;
  EFI_PHYSICAL_ADDRESS RsdpAddress;
  EFI_EVENT            EbsEvent;

  (VOID)PistaReconnectAll;
  (VOID)PistaSelfCheck;
  EbsEvent = NULL;

  Print (L"\n");
  Print (L"PistaAcpi - Windows on ARM bring-up boot path\n");
  Print (L"--------------------------------------------\n");

  //
  // Try PC USB-C virtual disk first (keeps USB clocks/PHY alive for Windows
  // pista_usb_disk.sys and lets Windows boot directly from PC image with zero
  // writes to internal userdata/super). Falls back to UFS volumes on timeout.
  //
  (VOID)PistaUsbBlkStart (8000);

  PistaReportVolumes (L"boot");
  Status = PistaLoadWindows (ImageHandle, &WindowsImage);
  if (EFI_ERROR (Status)) {
    Print (L"PistaAcpi: %s not found on USB-C virtual disk or UFS (%r).\n", PISTA_WINDOWS_LOADER, Status);
    PistaPause (L"\nPress any key (or wait 20s) to return to the boot menu...", 20);
    return Status;
  }

  Status = PistaInstallAcpiTables (&RsdpAddress);
  if (EFI_ERROR (Status)) {
    Print (L"PistaAcpi: failed to install ACPI tables: %r\n", Status);
    (VOID)PistaUsbOtgStop ();
    gBS->UnloadImage (WindowsImage);
    return Status;
  }

  /*
   * Best-effort Synaptics S3910 touch hardware bring-up before ExitBootServices:
   *  1) L4B 1.8V VDDIO via Qualcomm EFI_NPA_PROTOCOL (/pm/ldob4/{mV,mode,en})
   *  2) PM8550VS_J (SID 9) GPIO 3 (0-based 2) AVDD via gQcomPmicGpioProtocolGuid
   *  3) QUPv3 Wrap 1 + SPI4 clocks via EFI_CLOCK_PROTOCOL
   */
  {
    /* 1. L4B 1.8V via NPA (NpaDxe.efi +0x10 takes 6th arg OUT VOID **Client; +0x28 IssueScalarRequest) */
    EFI_GUID  NpaGuid = { 0x79D6C870, 0x725E, 0x489E, { 0xA0, 0xA1, 0x27, 0xE7, 0xA5, 0xD0, 0xCB, 0x35 } };
    typedef EFI_STATUS (EFIAPI *NPA_CREATE_FN)(CONST CHAR8 *, CONST CHAR8 *, UINT32, UINT32, VOID *, VOID **);
    typedef EFI_STATUS (EFIAPI *NPA_SCALAR_FN)(VOID *, UINT32);
    UINT64    *NpaVt = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol (&NpaGuid, NULL, (VOID **)&NpaVt)) && NpaVt != NULL) {
      NPA_CREATE_FN  NpaCreate = (NPA_CREATE_FN)(UINTN)NpaVt[2];  /* +0x10 */
      NPA_SCALAR_FN  NpaScalar = (NPA_SCALAR_FN)(UINTN)NpaVt[5];  /* +0x28 */
      VOID           *CliMv    = NULL;
      VOID           *CliMode  = NULL;
      VOID           *CliEn    = NULL;
      (VOID)NpaCreate ("/pm/ldob4/mV", "pista_ts", 0x40, 0, NULL, &CliMv);
      (VOID)NpaCreate ("/pm/ldob4/mode", "pista_ts", 0x40, 0, NULL, &CliMode);
      (VOID)NpaCreate ("/pm/ldob4/en", "pista_ts", 0x40, 0, NULL, &CliEn);
      if (CliMv != NULL)   { (VOID)NpaScalar (CliMv, 1800); }
      if (CliMode != NULL) { (VOID)NpaScalar (CliMode, 4); }
      if (CliEn != NULL)   { (VOID)NpaScalar (CliEn, 1); }
      Print (L"PistaAcpi: touch L4B 1.8V NPA mv=%p mode=%p en=%p\n", CliMv, CliMode, CliEn);
    }

    /* 2. PM8550VS_J (PmicIndex=9) GPIO 3 (0-based 2) AVDD boost enable */
    EFI_GUID  PmicGpioGuid = { 0x4BC5C6D7, 0x4CA4, 0x8835, { 0xD1, 0xBC, 0xD2, 0x9C, 0xC2, 0x02, 0x5D, 0x4A } };
    typedef EFI_STATUS (EFIAPI *PMIC_GPIO_SET_FN)(UINT32 PmicIdx, UINT32 Gpio, UINT32 Val);
    UINT64    *GpioVt = NULL;
    if (!EFI_ERROR (gBS->LocateProtocol (&PmicGpioGuid, NULL, (VOID **)&GpioVt)) && GpioVt != NULL) {
      PMIC_GPIO_SET_FN  FnEnable  = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[1];  /* +0x08 */
      PMIC_GPIO_SET_FN  FnCfgMode = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[2];  /* +0x10 */
      PMIC_GPIO_SET_FN  FnVoltSrc = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[8];  /* +0x40 */
      PMIC_GPIO_SET_FN  FnOutType = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[9];  /* +0x48 */
      PMIC_GPIO_SET_FN  FnOutLvl  = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[10]; /* +0x50 */
      PMIC_GPIO_SET_FN  FnDrvStr  = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[11]; /* +0x58 */
      PMIC_GPIO_SET_FN  FnFunc    = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[12]; /* +0x60 */
      PMIC_GPIO_SET_FN  FnPull    = (PMIC_GPIO_SET_FN)(UINTN)GpioVt[14]; /* +0x70 */
      EFI_STATUS        Gs;
      (VOID)FnFunc (9, 2, 0);
      (VOID)FnCfgMode (9, 2, 1);
      (VOID)FnOutType (9, 2, 0);
      (VOID)FnPull (9, 2, 5);
      (VOID)FnDrvStr (9, 2, 2);
      (VOID)FnVoltSrc (9, 2, 0);
      (VOID)FnOutLvl (9, 2, 1);
      Gs = FnEnable (9, 2, 1);
      Print (L"PistaAcpi: touch AVDD PM8550VS_J gpio3 -> %r\n", Gs);
    }

    /* 3. QUPv3 Wrap1 + SPI4 clocks */
    EFI_CLOCK_PROTOCOL  *ClockProto = NULL;
    STATIC CONST CHAR8  *CONST TouchClks[] = {
      "gcc_qupv3_wrap_1_m_ahb_clk",
      "gcc_qupv3_wrap_1_s_ahb_clk",
      "gcc_qupv3_wrap1_core_clk",
      "gcc_qupv3_wrap1_core_2x_clk",
      "gcc_qupv3_wrap1_s4_clk"
    };
    if (!EFI_ERROR (gBS->LocateProtocol (&gEfiClockProtocolGuid, NULL, (VOID **)&ClockProto)) &&
        ClockProto != NULL) {
      for (UINTN Ci = 0; Ci < ARRAY_SIZE (TouchClks); Ci++) {
        UINTN       ClkId = 0;
        UINT32      ResHz = 0;
        EFI_STATUS  Cs    = ClockProto->GetClockID (ClockProto, TouchClks[Ci], &ClkId);
        if (!EFI_ERROR (Cs)) {
          if (Ci == ARRAY_SIZE (TouchClks) - 1) {
            (VOID)ClockProto->SetClockFreqHz (ClockProto, ClkId, 19200000, EFI_CLOCK_FREQUENCY_HZ_CLOSEST, &ResHz);
          }
          Cs = ClockProto->EnableClock (ClockProto, ClkId);
        }
        Print (L"PistaAcpi: clk %a -> %r\n", TouchClks[Ci], Cs);
      }
    }
  }

  {
    EFI_STATUS  PcieStatus = Pcie0Initialize ();
    Print (L"PistaAcpi: PCIe0 WCN7860/7861 init -> %r\n", PcieStatus);
  }

  Print (L"PistaAcpi: starting %s\n", PISTA_WINDOWS_LOADER);

  mEbsReached = FALSE;
  if ((gST != NULL) && (gST->RuntimeServices != NULL)) {
    mOrigResetSystem                  = gST->RuntimeServices->ResetSystem;
    gST->RuntimeServices->ResetSystem = PistaPreEbsResetSystem;
    gST->RuntimeServices->Hdr.CRC32   = 0;
    gBS->CalculateCrc32 (
           gST->RuntimeServices,
           gST->RuntimeServices->Hdr.HeaderSize,
           &gST->RuntimeServices->Hdr.CRC32
           );
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  PistaOnExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &EbsEvent
                  );
  if (EFI_ERROR (Status)) {
    EbsEvent = NULL;
  }

  Status = gBS->StartImage (WindowsImage, NULL, NULL);

  PistaRestoreResetSystem ();
  if (EbsEvent != NULL) {
    gBS->CloseEvent (EbsEvent);
  }

  //
  // bootmgfw normally never returns.  If it does, withdraw the ACPI tables so
  // that a later ESP Linux / Android boot in the same session is unaffected.
  //
  Print (L"PistaAcpi: Windows loader returned %r, removing ACPI tables\n", Status);
  (VOID)PistaUsbOtgStop ();
  PistaPause (L"\nPress any key (or wait 30s) to return to the boot menu...", 30);
  gBS->InstallConfigurationTable (&gEfiAcpi20TableGuid, NULL);
  gBS->InstallConfigurationTable (&gEfiAcpi10TableGuid, NULL);
  gBS->UnloadImage (WindowsImage);
  return Status;
}
