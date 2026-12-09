/**
  SM8750 (pista) Windows kernel errata patches library.

  SPDX-License-Identifier: MIT
**/

#include <Library/DebugLib.h>
#include <Library/ErrataPatchesLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/AssemblyUtilsLib.h>

#include "PistaShellCode.h"

STATIC
VOID
ApplyReadActlrEl1Patch (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN EFI_PHYSICAL_ADDRESS  End
  )
{
  for (EFI_PHYSICAL_ADDRESS Current = Base; Current < End; Current += ARM64_INSTRUCTION_LENGTH) {
    UINT32  Instruction = ARM64_INSTRUCTION (Current);

    // Match: mrs x?, actlr_el1
    if ((Instruction & ~0x1F) != 0xD5381020) {
      continue;
    }

    // Replace with: mov x?, #0x0
    ARM64_INSTRUCTION (Current) = 0xD2800000 | (Instruction & 0x1F);

    WriteBackInvalidateDataCacheRange ((VOID *)Current, ARM64_INSTRUCTION_LENGTH);
    InvalidateInstructionCacheRange   ((VOID *)Current, ARM64_INSTRUCTION_LENGTH);

    DEBUG ((EFI_D_WARN, "[WINLOAD] Patched ACTLR_EL1 Instruction at 0x%p\n", Current));
  }
}

VOID
ApplyPlatformErrataPatches (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN EFI_PHYSICAL_ADDRESS  End
  )
{
  ApplyReadActlrEl1Patch (Base, End);
}

VOID
GetPlatformShellCode (
  OUT UINT8  **ShellCode,
  OUT UINTN  *ShellCodeSize
  )
{
  *ShellCode     = TransferToKernelShellCode;
  *ShellCodeSize = sizeof (TransferToKernelShellCode);
}
