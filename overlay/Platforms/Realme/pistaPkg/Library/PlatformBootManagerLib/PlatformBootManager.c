#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PeCoffGetEntryPointLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/RfsProtectionLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/Cpu.h>
#include <Protocol/DebugSupport.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/EFIScm.h>

STATIC
CONST CHAR8 *
PistaBaseName (
  IN CONST CHAR8 *Path)
{
  CONST CHAR8 *P;

  if (Path == NULL) {
    return "(unknown)";
  }

  P = Path + AsciiStrLen (Path);
  while (P > Path) {
    P--;
    if ((*P == '/') || (*P == '\\')) {
      return P + 1;
    }
  }

  return Path;
}

STATIC
VOID
PistaOut (
  IN CONST CHAR8 *AsciiStr)
{
  CHAR16 Wide[160];

  UnicodeSPrintAsciiFormat (Wide, sizeof (Wide), "%a", AsciiStr);
  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->OutputString (gST->ConOut, Wide);
  }
}

STATIC
VOID
PistaDumpAddr (
  IN CONST CHAR8 *Tag,
  IN UINT64       Addr)
{
  CHAR8  Buf[160];
  UINTN  Base = 0;
  VOID  *Pdb  = NULL;

  Base = PeCoffSearchImageBase ((UINTN)Addr);
  if (Base != 0) {
    Pdb = PeCoffLoaderGetPdbPointer ((VOID *)Base);
    AsciiSPrint (
      Buf,
      sizeof (Buf),
      "    %a: %a +0x%x (Base=0x%lx)\r\n",
      Tag,
      PistaBaseName ((CONST CHAR8 *)Pdb),
      (UINT32)(Addr - Base),
      (UINT64)Base
      );
  } else {
    AsciiSPrint (Buf, sizeof (Buf), "    %a: 0x%012lx (no PE)\r\n", Tag, Addr);
  }

  PistaOut (Buf);
}

STATIC
VOID
EFIAPI
PistaSyncExceptionHandler (
  IN     EFI_EXCEPTION_TYPE ExceptionType,
  IN OUT EFI_SYSTEM_CONTEXT SystemContext)
{
  EFI_SYSTEM_CONTEXT_AARCH64 *Ctx = SystemContext.SystemContextAArch64;
  CHAR8                       Buf[160];

  PistaOut ("\r\n\r\n\r\n    === PISTA SYNC EXCEPTION ===\r\n");

  AsciiSPrint (Buf, sizeof (Buf), "    ELR=0x%012lx LR=0x%012lx\r\n", Ctx->ELR, Ctx->LR);
  PistaOut (Buf);

  AsciiSPrint (Buf, sizeof (Buf), "    ESR=0x%08x  FAR=0x%012lx\r\n", (UINT32)Ctx->ESR, Ctx->FAR);
  PistaOut (Buf);

  AsciiSPrint (Buf, sizeof (Buf), "    X0 =0x%012lx X8 =0x%012lx\r\n", Ctx->X0, Ctx->X8);
  PistaOut (Buf);

  PistaDumpAddr ("PC", Ctx->ELR);
  PistaDumpAddr ("LR", Ctx->LR);

  CpuDeadLoop ();
}

STATIC
VOID
RegisterPistaExceptionHandler (VOID)
{
  EFI_STATUS             Status;
  EFI_CPU_ARCH_PROTOCOL *Cpu = NULL;

  Status = gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&Cpu);
  if (!EFI_ERROR (Status) && (Cpu != NULL)) {
    Cpu->RegisterInterruptHandler (Cpu, EXCEPT_AARCH64_SYNCHRONOUS_EXCEPTIONS, PistaSyncExceptionHandler);
  }
}

STATIC
VOID
RegisterNoStartupShellBootOption (VOID)
{
  EFI_STATUS                        Status;
  EFI_LOADED_IMAGE_PROTOCOL        *LoadedImg = NULL;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH FileNode;
  EFI_DEVICE_PATH_PROTOCOL         *DevicePath = NULL;
  EFI_BOOT_MANAGER_LOAD_OPTION      NewOption;
  CHAR16                            ShellArgs[] = L"-nostartup -nomap";

  Status = gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImg);
  if (EFI_ERROR (Status) || (LoadedImg == NULL)) {
    return;
  }

  EfiInitializeFwVolDevicepathNode (&FileNode, FixedPcdGetPtr (PcdShellFile));
  DevicePath = AppendDevicePathNode (DevicePathFromHandle (LoadedImg->DeviceHandle), (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  if (DevicePath == NULL) {
    return;
  }

  Status = EfiBootManagerInitializeLoadOption (
             &NewOption,
             LoadOptionNumberUnassigned,
             LoadOptionTypeBoot,
             LOAD_OPTION_ACTIVE,
             L"UEFI Shell",
             DevicePath,
             (UINT8 *)ShellArgs,
             (UINT32)sizeof (ShellArgs)
             );
  FreePool (DevicePath);
  if (EFI_ERROR (Status)) {
    return;
  }

  EfiBootManagerAddLoadOptionVariable (&NewOption, (UINTN)-1);
  EfiBootManagerFreeLoadOption (&NewOption);
}

EFI_HANDLE
EFIAPI
DeviceBootManagerBeforeConsole (
  OUT EFI_DEVICE_PATH_PROTOCOL  **DevicePath,
  OUT BDS_CONSOLE_CONNECT_ENTRY **PlatformConsoles)
{
  RegisterNoStartupShellBootOption ();
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL**
EFIAPI
DeviceBootManagerAfterConsole ()
{
  RegisterPistaExceptionHandler ();

  // GT7 Pro (pista) 无 SD 卡槽，跳过 gSdCardInitGuid（触发 SdccDxe 会卡死）。
  return NULL;
}

STATIC
VOID
DummyNotify (
  IN EFI_EVENT Event,
  IN VOID     *Context)
{
  return;
}

EFI_DEVICE_PATH_PROTOCOL**
EFIAPI
DeviceBootManagerOnDemandConInConnect ()
{
  EFI_STATUS Status;
  EFI_EVENT  InitEvent;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, DummyNotify, NULL, &gUsbControllerInitGuid, &InitEvent);
  if (!EFI_ERROR (Status)) {
    gBS->SignalEvent (InitEvent);
    gBS->CloseEvent  (InitEvent);
  }

  return NULL;
}

VOID
EFIAPI
DeviceBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return;
}

EFI_STATUS
EFIAPI
DeviceBootManagerPriorityBoot (IN OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return EFI_SUCCESS;
}

VOID
EFIAPI
DeviceBootManagerUnableToBoot ()
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;

  Print (L"    [pista] No bootable OS -> opening Boot Manager Menu...\n");
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  if (!EFI_ERROR (Status)) {
    EfiBootManagerBoot           (&LoadOption);
    EfiBootManagerFreeLoadOption (&LoadOption);
  }
}

STATIC
VOID
ExitBootServicesCallback (
  IN EFI_EVENT Event,
  IN VOID     *Context)
{
  EFI_STATUS         Status;
  QCOM_SCM_PROTOCOL *ScmProtocol;

  Status = gBS->LocateProtocol (&gQcomScmProtocolGuid, NULL, (VOID *)&ScmProtocol);
  if (EFI_ERROR (Status)) {
    return;
  }

  ScmProtocol->ScmExitBootServicesHandler (ScmProtocol);
}

STATIC
VOID
EFIAPI
RegisterEBSCallback ()
{
  EFI_STATUS Status;
  EFI_EVENT  EBSEvent;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ExitBootServicesCallback, NULL, &gEfiEventExitBootServicesGuid, &EBSEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Create ExitBootServices Event! Status = %r\n", __FUNCTION__, Status));
  }
}

VOID
EFIAPI
DeviceBootManagerBdsEntry ()
{
  RegisterPistaExceptionHandler ();
  ProtectRfsSharedArea ();
  RegisterEBSCallback ();
}
