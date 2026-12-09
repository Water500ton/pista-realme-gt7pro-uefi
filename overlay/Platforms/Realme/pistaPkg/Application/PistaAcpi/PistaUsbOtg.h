/** @file
  Board-specific, boot-services-only USB OTG power for realme GT7 Pro.

  Copyright (c) 2026, pista UEFI contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef PISTA_USB_OTG_H_
#define PISTA_USB_OTG_H_

#include <Uefi.h>

// Private resident driver: loaded only by the Windows entry. Its callbacks
// remain valid even when an application returns with a failed GLINK close.
#define PISTA_USB_OTG_PROTOCOL_GUID \
  { 0x56D4A901, 0xDDCF, 0x41A3, { 0x8E, 0x25, 0xB2, 0x40, 0x01, 0x21, 0xA7, 0xC9 } }
#define PISTA_USB_OTG_DRIVER_GUID \
  { 0x82B091A5, 0xC873, 0x4D42, { 0xAC, 0x53, 0x91, 0xAD, 0xF4, 0xC2, 0x79, 0x61 } }

typedef EFI_STATUS (EFIAPI *PISTA_USB_OTG_OPERATION)(VOID);
typedef struct {
  UINT64                   Revision;
  PISTA_USB_OTG_OPERATION   Start;
  PISTA_USB_OTG_OPERATION   Stop;
} PISTA_USB_OTG_PROTOCOL;

/**
  Prepare host power for the Windows boot path. Refuses to source into an
  already powered port. Rolls back partial changes on failure and registers
  one best-effort shutdown before ExitBootServices. Remote-service failure
  cannot be turned into a hardware shutdown guarantee by this interface.
  No hardware writes occur on other entries.
**/
EFI_STATUS
PistaUsbOtgStart (
  VOID
  );

/** Stop only the power sequence owned by this application; safe to repeat. **/
EFI_STATUS
PistaUsbOtgStop (
  VOID
  );

#endif
