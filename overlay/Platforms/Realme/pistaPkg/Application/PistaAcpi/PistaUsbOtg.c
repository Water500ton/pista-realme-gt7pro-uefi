/** @file
  Load the resident board OTG driver only from the Windows boot entry.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Pi/PiFirmwareFile.h>
#include <Pi/PiFirmwareVolume.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/FirmwareVolume2.h>
#include "PistaUsbOtg.h"

STATIC EFI_GUID  mOtgProtocolGuid = PISTA_USB_OTG_PROTOCOL_GUID;
STATIC EFI_GUID  mOtgDriverGuid   = PISTA_USB_OTG_DRIVER_GUID;

STATIC
EFI_STATUS
PistaFindOtg (
  OUT PISTA_USB_OTG_PROTOCOL **Protocol
  )
{
  EFI_STATUS  Status;

  *Protocol = NULL;
  Status = gBS->LocateProtocol (&mOtgProtocolGuid, NULL, (VOID **)Protocol);
  if (!EFI_ERROR (Status) &&
      ((*Protocol == NULL) || ((*Protocol)->Revision != 1) ||
       ((*Protocol)->Start == NULL) || ((*Protocol)->Stop == NULL))) {
    return EFI_UNSUPPORTED;
  }

  return Status;
}

EFI_STATUS
PistaUsbOtgStart (
  VOID
  )
{
  EFI_STATUS                     Status;
  EFI_HANDLE                     *Handles;
  EFI_HANDLE                     Driver;
  UINTN                          Count;
  UINTN                          Index;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH File;
  EFI_DEVICE_PATH_PROTOCOL        *Path;
  PISTA_USB_OTG_PROTOCOL          *Protocol;

  Status = PistaFindOtg (&Protocol);
  if (Status == EFI_NOT_FOUND) {
    Handles = NULL;
    Status = gBS->LocateHandleBuffer (
                    ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL,
                    &Count, &Handles);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    EfiInitializeFwVolDevicepathNode (&File, &mOtgDriverGuid);
    Status = EFI_NOT_FOUND;
    for (Index = 0; Index < Count; Index++) {
      Path = AppendDevicePathNode (DevicePathFromHandle (Handles[Index]), (EFI_DEVICE_PATH_PROTOCOL *)&File);
      if (Path == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }

      Status = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, &Driver);
      FreePool (Path);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Status = gBS->StartImage (Driver, NULL, NULL);
      if (EFI_ERROR (Status)) {
        gBS->UnloadImage (Driver);
        break;
      }

      Status = PistaFindOtg (&Protocol);
      break;
    }

    FreePool (Handles);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  return Protocol->Start ();
}

EFI_STATUS
PistaUsbOtgStop (
  VOID
  )
{
  PISTA_USB_OTG_PROTOCOL  *Protocol;
  EFI_STATUS             Status;

  Status = PistaFindOtg (&Protocol);
  return (Status == EFI_NOT_FOUND) ? EFI_SUCCESS :
         (EFI_ERROR (Status) ? Status : Protocol->Stop ());
}
