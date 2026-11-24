#include <Uefi.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>

EFI_STATUS
EFIAPI
PistaMarkAEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  volatile UINT32 *Fb = (volatile UINT32 *)(UINTN)0xFC800000;
  UINTN X, Y;

  for (Y = 80; Y < 380; Y++) {
    for (X = 80; X < 380; X++) {
      Fb[Y * 1264 + X] = 0x00FF0000;
    }
  }
  gBS->Stall (30000000);
  return EFI_SUCCESS;
}
