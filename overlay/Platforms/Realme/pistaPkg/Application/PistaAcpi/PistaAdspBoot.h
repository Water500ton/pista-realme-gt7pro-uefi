/** @file
  Direct PMIH010X (SPMI Bus 0, SID 7) SCPQ_HS_DCDC 5V OTG boost control
  for the Windows (ACPI) boot path.

  Copyright (c) 2026, pista UEFI contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef PISTA_ADSP_BOOT_H_
#define PISTA_ADSP_BOOT_H_

#include <Uefi.h>

/**
  Enable 5V OTG VBUS boost via PMIH010X SCPQ_HS_DCDC (0x2700) over SPMI
  (with external-VBUS safety gate and 500 mA bring-up limit) and start
  USB Host controller mode.

  @retval EFI_SUCCESS  5V OTG boost enabled and USB Host mode started.
  @retval Others       SPMI unavailable, external VBUS present, or write denied.
**/
EFI_STATUS
PistaAdspEnsureStarted (
  VOID
  );

/**
  Disable 5V OTG VBUS boost and restore saved PMIH010X DCDC registers.
**/
VOID
PistaAdspStopOtg (
  VOID
  );

#endif // PISTA_ADSP_BOOT_H_
