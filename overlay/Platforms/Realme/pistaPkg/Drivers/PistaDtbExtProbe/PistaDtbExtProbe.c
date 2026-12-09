#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>

extern EFI_GUID gEfiDtbExtensionHobGuid;

EFI_STATUS
EFIAPI
PistaDtbExtProbeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HOB_GUID_TYPE *Hob;

  DEBUG ((DEBUG_ERROR, "PistaDtbExt: probe start\n"));
  Print (L"\nPistaDtbExt probe\n");
  Hob = GetFirstGuidHob (&gEfiDtbExtensionHobGuid);
  if (Hob == NULL) {
    DEBUG ((DEBUG_ERROR, "PistaDtbExt: DTB extension HOB absent\n"));
    Print (L"DTB extension HOB: ABSENT\n");
  } else if (GET_GUID_HOB_DATA_SIZE (Hob) < sizeof (EFI_PHYSICAL_ADDRESS)) {
    DEBUG ((DEBUG_ERROR, "PistaDtbExt: HOB present, invalid size=%u\n", GET_GUID_HOB_DATA_SIZE (Hob)));
    Print (L"DTB extension HOB: BAD SIZE %u\n", GET_GUID_HOB_DATA_SIZE (Hob));
  } else {
    EFI_PHYSICAL_ADDRESS ExtensionAddress;

    CopyMem (&ExtensionAddress, GET_GUID_HOB_DATA (Hob), sizeof (ExtensionAddress));
    DEBUG ((DEBUG_ERROR, "PistaDtbExt: HOB present size=%u extension=0x%lx (not dereferenced)\n",
            GET_GUID_HOB_DATA_SIZE (Hob), ExtensionAddress));
    Print (L"DTB extension HOB: PRESENT\nsize=%u addr=0x%lx (not dereferenced)\n",
           GET_GUID_HOB_DATA_SIZE (Hob), ExtensionAddress);
  }

  Print (L"No ADSP load attempted. Auto-continue in 15 seconds.\n");
  DEBUG ((DEBUG_ERROR, "PistaDtbExt: probe end\n"));
  gBS->Stall (15000000);
  return EFI_SUCCESS;
}
