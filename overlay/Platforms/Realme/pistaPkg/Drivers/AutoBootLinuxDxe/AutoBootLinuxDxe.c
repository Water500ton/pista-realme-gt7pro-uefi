/**
  AutoBootLinuxDxe - 在 BDS 里自动引导内嵌内核

  历史版本的做法是"遍历所有 LoadedImage，挑一个小于 1MB 的镜像直接当函数指针调用"，
  这会随机跳进别的驱动的入口、而且没有 LoadedImage 上下文，属于必然崩溃的写法。

  现在的做法是纯数据驱动，不劫持任何指针：
    1. 在本 FV 里按 FILE_GUID 找到 LinuxLoaderApp，取出它的设备路径；
    2. 用这条路径生成一个标准 UEFI 启动项 Boot00A0；
    3. 把 Boot00A0 放到 BootOrder 首位，并设置 BootNext=0x00A0；
    4. BDS 在控制台就绪后按启动项正常 LoadImage/StartImage 它 —— 屏幕上看得到
       LinuxLoaderApp 的打印，失败也只是回到 Shell，不会卡死。

  关掉自动引导：把变量 PistaAutoBoot 写成 0（UINT8），或删除 Boot00A0。
**/

#include <Uefi.h>
#include <Pi/PiFirmwareVolume.h>
#include <Pi/PiFirmwareFile.h>
#include <Library/UefiLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/Bds.h>
#include <Protocol/FirmwareVolume2.h>
#include <Guid/GlobalVariable.h>

#include "../../Include/PistaBoot.h"

#define PISTA_BOOT_OPTION_NUMBER   0x00A0
STATIC CONST CHAR16  mBootOptionName[]  = L"Boot00A0";
STATIC CONST CHAR16  mBootOptionDescr[] = L"Pista Linux (embedded kernel)";
STATIC CONST CHAR16  mAutoBootVar[]     = L"PistaAutoBoot";

STATIC EFI_EVENT  mBdsEvent       = NULL;
STATIC VOID      *mBdsRegistration = NULL;

/**
  在本 FV 里找 LinuxLoaderApp，返回它的设备路径。
**/
STATIC
EFI_STATUS
FindLoaderApp (
  OUT EFI_DEVICE_PATH_PROTOCOL  **AppDp
  )
{
  EFI_STATUS                     Status;
  EFI_HANDLE                    *Handles = NULL;
  UINTN                          Count   = 0;
  UINTN                          Index;
  CONST EFI_GUID                 AppGuid = PISTA_LOADER_APP_FILE_GUID;

  *AppDp = NULL;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiFirmwareVolume2ProtocolGuid,
                  NULL,
                  &Count,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < Count; Index++) {
    EFI_FIRMWARE_VOLUME2_PROTOCOL *Fv = NULL;
    EFI_DEVICE_PATH_PROTOCOL      *FvDp = NULL;
    VOID                          *Key = NULL;
    EFI_FV_FILETYPE                Type;
    EFI_GUID                       NameGuid;
    EFI_FV_FILE_ATTRIBUTES         Attributes;
    UINTN                          Size;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) ||
        (Fv == NULL))
    {
      continue;
    }

    Key = AllocateZeroPool (Fv->KeySize);
    if (Key == NULL) {
      continue;
    }

    for ( ; ;) {
      Type   = EFI_FV_FILETYPE_ALL;
      Status = Fv->GetNextFile (Fv, Key, &Type, &NameGuid, &Attributes, &Size);
      if (EFI_ERROR (Status)) {
        break;
      }

      if (!CompareGuid (&NameGuid, &AppGuid)) {
        continue;
      }

      if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, (VOID **)&FvDp)) ||
          (FvDp == NULL))
      {
        break;
      }

      {
        MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;

        ZeroMem (&FileNode, sizeof (FileNode));
        FileNode.Header.Type    = MEDIA_DEVICE_PATH;
        FileNode.Header.SubType = MEDIA_PIWG_FW_FILE_DP;
        SetDevicePathNodeLength (&FileNode.Header, sizeof (FileNode));
        CopyGuid (&FileNode.FvFileName, &AppGuid);

        *AppDp = AppendDevicePathNode (FvDp, (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
      }

      FreePool (Key);
      FreePool (Handles);
      if (*AppDp == NULL) {
        return EFI_OUT_OF_RESOURCES;
      }

      return EFI_SUCCESS;
    }

    FreePool (Key);
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

/**
  写 Boot00A0 变量。
**/
STATIC
EFI_STATUS
WriteBootOption (
  IN EFI_DEVICE_PATH_PROTOCOL  *AppDp
  )
{
  UINTN             DpSize   = GetDevicePathSize (AppDp);
  UINTN             DescSize = StrSize (mBootOptionDescr);
  UINTN             OptSize  = sizeof (EFI_LOAD_OPTION) + DescSize + DpSize;
  EFI_LOAD_OPTION  *Option;
  EFI_STATUS        Status;

  Option = AllocateZeroPool (OptSize);
  if (Option == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Option->Attributes         = LOAD_OPTION_ACTIVE | LOAD_OPTION_CATEGORY_APP;
  Option->FilePathListLength = (UINT16)DpSize;
  CopyMem ((UINT8 *)Option + sizeof (EFI_LOAD_OPTION), mBootOptionDescr, DescSize);
  CopyMem ((UINT8 *)Option + sizeof (EFI_LOAD_OPTION) + DescSize, AppDp, DpSize);

  Status = gRT->SetVariable (
                  (CHAR16 *)mBootOptionName,
                  &gEfiGlobalVariableGuid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  OptSize,
                  Option
                  );

  FreePool (Option);
  return Status;
}

/**
  把 Boot00A0 放到 BootOrder 首位（保留其它项）。
**/
STATIC
EFI_STATUS
PrependBootOrder (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8      *Old     = NULL;
  UINTN       OldSize = 0;
  UINTN       OldCount;
  UINTN       NewCount = 1;
  UINT16     *New;
  UINTN       Index;
  UINTN       Out;

  Status = gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, NULL, &OldSize, NULL);
  if ((Status == EFI_BUFFER_TOO_SMALL) && (OldSize > 0)) {
    Old = AllocatePool (OldSize);
    if (Old == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Status = gRT->GetVariable (L"BootOrder", &gEfiGlobalVariableGuid, NULL, &OldSize, Old);
    if (EFI_ERROR (Status)) {
      FreePool (Old);
      Old    = NULL;
      OldSize = 0;
    }
  }

  OldCount = OldSize / sizeof (UINT16);
  for (Index = 0; Index < OldCount; Index++) {
    if (((UINT16 *)Old)[Index] != PISTA_BOOT_OPTION_NUMBER) {
      NewCount++;
    }
  }

  New = AllocatePool (NewCount * sizeof (UINT16));
  if (New == NULL) {
    if (Old != NULL) {
      FreePool (Old);
    }

    return EFI_OUT_OF_RESOURCES;
  }

  New[0] = PISTA_BOOT_OPTION_NUMBER;
  Out    = 1;
  for (Index = 0; Index < OldCount; Index++) {
    if (((UINT16 *)Old)[Index] != PISTA_BOOT_OPTION_NUMBER) {
      New[Out++] = ((UINT16 *)Old)[Index];
    }
  }

  Status = gRT->SetVariable (
                  L"BootOrder",
                  &gEfiGlobalVariableGuid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  NewCount * sizeof (UINT16),
                  New
                  );

  FreePool (New);
  if (Old != NULL) {
    FreePool (Old);
  }

  return Status;
}

/**
  设置 BootNext。
**/
STATIC
EFI_STATUS
SetBootNext (
  VOID
  )
{
  UINT16      Next = PISTA_BOOT_OPTION_NUMBER;

  return gRT->SetVariable (
                L"BootNext",
                &gEfiGlobalVariableGuid,
                EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                sizeof (Next),
                &Next
                );
}

/**
  BDS 协议装上时再确认一次 BootNext —— BdsEntry 会在 PlatformBootManagerBeforeConsole
  之前缓存 BootNext，这个通知正好在它之前触发。
**/
STATIC
VOID
EFIAPI
OnBdsArchInstalled (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  SetBootNext ();
}

/**
  入口。
**/
EFI_STATUS
EFIAPI
AutoBootLinuxDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                  Status;
  EFI_DEVICE_PATH_PROTOCOL   *AppDp = NULL;
  UINT8                       AutoBoot = 1;
  UINTN                       Size;

  Size = sizeof (AutoBoot);
  if (!EFI_ERROR (gRT->GetVariable ((CHAR16 *)mAutoBootVar, &gEfiGlobalVariableGuid, NULL, &Size, &AutoBoot)) &&
      (AutoBoot == 0))
  {
    DEBUG ((DEBUG_INFO, "%a: PistaAutoBoot=0，跳过自动引导\n", __func__));
    return EFI_SUCCESS;
  }

  Status = FindLoaderApp (&AppDp);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: 固件卷里找不到 LinuxLoaderApp (%r)\n", __func__, Status));
    return EFI_SUCCESS;   /* 不阻塞 BDS，退到 Shell */
  }

  Status = WriteBootOption (AppDp);
  DEBUG ((DEBUG_INFO, "%a: 写 Boot00A0 %r\n", __func__, Status));

  Status = PrependBootOrder ();
  DEBUG ((DEBUG_INFO, "%a: 更新 BootOrder %r\n", __func__, Status));

  Status = SetBootNext ();
  DEBUG ((DEBUG_INFO, "%a: 设 BootNext=0x%04x %r\n", __func__, PISTA_BOOT_OPTION_NUMBER, Status));

  /* BDS 起来前再确认一次 */
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnBdsArchInstalled, NULL, &mBdsEvent);
  if (!EFI_ERROR (Status)) {
    gBS->RegisterProtocolNotify (&gEfiBdsArchProtocolGuid, mBdsEvent, &mBdsRegistration);
  }

  FreePool (AppDp);
  return EFI_SUCCESS;
}
