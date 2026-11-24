/** @file
  EspLinuxBoot - 内置 UEFI 启动项：从 UFS/USB 的任意 FAT (ESP) 分区读取
    \boot\Image.efi
    \boot\pista.dtb    (可选，存在则覆盖安装到 gFdtTableGuid)
    \boot\initrd.img   (可选，存在则通过 EFI stub 参数 initrd=\boot\initrd.img 传入)
    \boot\cmdline.txt  (可选，首行非注释文本作为内核命令行)
  然后通过标准 LoadImage() + StartImage() 启动 ARM64 Linux EFI stub。
**/

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Guid/Fdt.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FileHandleLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#define KERNEL_PATH   L"\\boot\\Image.efi"
#define DTB_PATH      L"\\boot\\pista.dtb"
#define INITRD_PATH   L"\\boot\\initrd.img"
#define CMDLINE_PATH  L"\\boot\\cmdline.txt"

STATIC
EFI_STATUS
ReadWholeFile (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CHAR16             *Path,
  OUT VOID              **Buffer,
  OUT UINTN              *Size
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL *File = NULL;
  EFI_FILE_INFO     *Info = NULL;
  UINTN              FileSize;
  VOID              *Data;

  *Buffer = NULL;
  *Size   = 0;

  Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Info = FileHandleGetInfo (File);
  if (Info == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  FileSize = (UINTN)Info->FileSize;
  FreePool (Info);

  if (FileSize == 0) {
    File->Close (File);
    return EFI_LOAD_ERROR;
  }

  Data = AllocatePool (FileSize + 2);
  if (Data == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->Read (File, &FileSize, Data);
  File->Close (File);
  if (EFI_ERROR (Status)) {
    FreePool (Data);
    return Status;
  }

  ((UINT8 *)Data)[FileSize]     = 0;
  ((UINT8 *)Data)[FileSize + 1] = 0;

  *Buffer = Data;
  *Size   = FileSize;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
FileExists (
  IN EFI_FILE_PROTOCOL *Root,
  IN CHAR16            *Path
  )
{
  EFI_FILE_PROTOCOL *File = NULL;
  EFI_STATUS         Status;

  Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
  if (!EFI_ERROR (Status) && (File != NULL)) {
    File->Close (File);
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
ParseCmdlineFile (
  IN  CONST CHAR8 *Raw,
  OUT CHAR16      *OutBuf,
  IN  UINTN        OutChars
  )
{
  CONST CHAR8 *P = Raw;
  CONST CHAR8 *LineStart;
  UINTN        Len;
  CHAR8        Line[1024];

  OutBuf[0] = L'\0';
  if (Raw == NULL) {
    return;
  }

  while (*P != '\0') {
    while (*P == ' ' || *P == '\t' || *P == '\r' || *P == '\n') {
      P++;
    }
    if (*P == '\0') {
      break;
    }

    LineStart = P;
    while (*P != '\0' && *P != '\r' && *P != '\n') {
      P++;
    }

    if (*LineStart == '#') {
      continue;
    }

    Len = (UINTN)(P - LineStart);
    if (Len >= sizeof (Line)) {
      Len = sizeof (Line) - 1;
    }
    CopyMem (Line, LineStart, Len);
    Line[Len] = '\0';
    UnicodeSPrintAsciiFormat (OutBuf, OutChars * sizeof (CHAR16), "%a", Line);
    return;
  }
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_STATUS                        Status;
  EFI_HANDLE                       *Handles     = NULL;
  UINTN                             HandleCount = 0;
  UINTN                             Idx;
  EFI_HANDLE                        FoundFsHandle = NULL;
  EFI_FILE_PROTOCOL                *FoundRoot     = NULL;
  VOID                             *DtbBuf        = NULL;
  UINTN                             DtbSize       = 0;
  VOID                             *CmdRaw        = NULL;
  UINTN                             CmdSize       = 0;
  EFI_DEVICE_PATH_PROTOCOL         *KernelDp      = NULL;
  EFI_HANDLE                        KernelHandle  = NULL;
  EFI_LOADED_IMAGE_PROTOCOL        *LoadedImage   = NULL;
  CHAR16                            ExtraCmd[1024];
  CHAR16                            FullCmd[1280];
  BOOLEAN                           HasInitrd;

  Print (L"=== Pista ESP Linux Boot ===\n");

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status) || (HandleCount == 0)) {
    Print (L"[!] 未发现任何 FAT/ESP 文件系统 (%r)\n", Status);
    return EFI_NOT_FOUND;
  }

  Print (L"[*] 扫描 %u 个文件系统寻找 %s ...\n", (UINTN)HandleCount, KERNEL_PATH);

  for (Idx = 0; Idx < HandleCount; Idx++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs   = NULL;
    EFI_FILE_PROTOCOL               *Root = NULL;

    Status = gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || (Fs == NULL)) {
      continue;
    }

    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || (Root == NULL)) {
      continue;
    }

    if (FileExists (Root, KERNEL_PATH)) {
      FoundFsHandle = Handles[Idx];
      FoundRoot     = Root;
      Print (L"[+] 在 FS[%u] 找到 %s\n", (UINTN)Idx, KERNEL_PATH);
      break;
    }

    Root->Close (Root);
  }

  FreePool (Handles);

  if (FoundRoot == NULL) {
    Print (L"[!] 所有分区均未找到 %s，退回菜单/Shell。\n", KERNEL_PATH);
    return EFI_NOT_FOUND;
  }

  // 1) 可选 DTB -> 安装到 gFdtTableGuid
  Status = ReadWholeFile (FoundRoot, DTB_PATH, &DtbBuf, &DtbSize);
  if (!EFI_ERROR (Status) && (DtbBuf != NULL) && (DtbSize >= 40)) {
    UINT8 *B = (UINT8 *)DtbBuf;
    if ((B[0] == 0xD0) && (B[1] == 0x0D) && (B[2] == 0xFE) && (B[3] == 0xED)) {
      // 必须用 AcpiReclaimMemory/RuntimeServicesData 或 BootServicesData（内核 stub 在 EBS 前读）
      VOID *AlignedDtb = AllocatePages (EFI_SIZE_TO_PAGES (DtbSize));
      if (AlignedDtb != NULL) {
        CopyMem (AlignedDtb, DtbBuf, DtbSize);
        Status = gBS->InstallConfigurationTable (&gFdtTableGuid, AlignedDtb);
        Print (L"[+] DTB (%s, %u B) -> gFdtTableGuid: %r\n", DTB_PATH, (UINTN)DtbSize, Status);
      }
    } else {
      Print (L"[!] %s 不是合法 FDT，忽略\n", DTB_PATH);
    }
    FreePool (DtbBuf);
  } else {
    Print (L"[*] 未发现 %s，沿用固件默认 DTB\n", DTB_PATH);
  }

  // 2) 检查 initrd.img 与 cmdline.txt
  HasInitrd = FileExists (FoundRoot, INITRD_PATH);
  Print (L"[*] initrd (%s): %s\n", INITRD_PATH, HasInitrd ? L"存在" : L"无");

  ExtraCmd[0] = L'\0';
  if (!EFI_ERROR (ReadWholeFile (FoundRoot, CMDLINE_PATH, &CmdRaw, &CmdSize))) {
    ParseCmdlineFile ((CONST CHAR8 *)CmdRaw, ExtraCmd, ARRAY_SIZE (ExtraCmd));
    FreePool (CmdRaw);
  }
  if (ExtraCmd[0] == L'\0') {
    UnicodeSPrint (ExtraCmd, sizeof (ExtraCmd), L"console=tty0 loglevel=7 ignore_loglevel rootwait rw");
  }

  if (HasInitrd) {
    UnicodeSPrint (FullCmd, sizeof (FullCmd), L"initrd=%s %s", INITRD_PATH, ExtraCmd);
  } else {
    UnicodeSPrint (FullCmd, sizeof (FullCmd), L"%s", ExtraCmd);
  }
  Print (L"[*] cmdline: %s\n", FullCmd);

  FoundRoot->Close (FoundRoot);

  // 3) 用 FileDevicePath 加载内核（这样 EFI stub 才能在同卷解析 initrd=\boot\initrd.img）
  KernelDp = FileDevicePath (FoundFsHandle, KERNEL_PATH);
  if (KernelDp == NULL) {
    Print (L"[!] 构造内核 DevicePath 失败\n");
    return EFI_OUT_OF_RESOURCES;
  }

  Print (L"[*] LoadImage(%s)...\n", KERNEL_PATH);
  Status = gBS->LoadImage (FALSE, ImageHandle, KernelDp, NULL, 0, &KernelHandle);
  FreePool (KernelDp);
  if (EFI_ERROR (Status)) {
    Print (L"[!] LoadImage 失败: %r\n", Status);
    return Status;
  }

  Status = gBS->HandleProtocol (KernelHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage);
  if (!EFI_ERROR (Status) && (LoadedImage != NULL)) {
    UINTN OptBytes = StrSize (FullCmd);
    VOID *OptCopy  = AllocateCopyPool (OptBytes, FullCmd);
    if (OptCopy != NULL) {
      LoadedImage->LoadOptions     = OptCopy;
      LoadedImage->LoadOptionsSize = (UINT32)OptBytes;
    }
  }

  Print (L"[*] StartImage(内核)...\n");
  Status = gBS->StartImage (KernelHandle, NULL, NULL);
  Print (L"[!] StartImage 返回: %r\n", Status);
  return Status;
}
