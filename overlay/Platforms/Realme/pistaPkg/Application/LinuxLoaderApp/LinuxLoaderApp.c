/**
  LinuxLoaderApp - 从固件卷启动内嵌的 arm64 Linux 内核

  背景：pista 的 userdata/boot 分区是 ext4，UEFI 侧 SimpleFileSystem 看不到，
  所以内核不再从文件系统读取，而是作为 FV.PISTA_PAYLOAD 的 FFS 文件烧进固件：

    FD  0xA7100000 + 0x000000 : FVMAIN_COMPACT
    FD  0xA7100000 + 0x300000 : FV.PISTA_PAYLOAD
                                 FILE FREEFORM    = 内核 Image 的 LZMA 流 (SECTION RAW) → 应用内解压
                                 FILE FREEFORM    = DTB        (SECTION RAW)

  启动方式：内核 Image 自带 arm64 EFI stub（首字节 MZ，0x38 处 "ARM\x64"），
  因此走标准 UEFI 路径 —— LoadImage() + StartImage()，由 stub 自己完成
  ExitBootServices、建立 EFI 内存图、安装 FDT。这比手工跳 x0..x3 更可靠：
  pista 的 DTB 里 /memory 是空的（合成 DTB 丢了 memory 节点），而
  drivers/firmware/efi/efi-init.c 在 EFI 启动时会丢弃 DT 里的 memblock、
  改用 UEFI 内存图 —— 正好绕开这个坑。

  用法（也可从 Shell 手工运行）：
    LinuxLoaderApp            自动启动
    LinuxLoaderApp -info      只打印固件卷 / 文件 / 内存信息
    LinuxLoaderApp -cmdline="console=ttyMSM0,115200n8 loglevel=7"
                              覆盖内核命令行（默认用 DTB /chosen/bootargs）
**/

#include <Uefi.h>
#include <Pi/PiDxeCis.h>
#include <Pi/PiFirmwareVolume.h>
#include <Pi/PiFirmwareFile.h>
#include <Library/UefiLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/DevicePath.h>
#include <Protocol/LoadedImage.h>
#include <Guid/Fdt.h>
#include <IndustryStandard/PeImage.h>

#include "../../Include/PistaBoot.h"

/* ---- Mu 自带的 LZMA SDK（MdeModulePkg/Library/LzmaCustomDecompressLib/Sdk/C/LzmaDec.c）
 * 直接编进本模块，避免 NULL-class 库无法在 INF 里声明的问题。
 * 二进制格式 = LZMA-alone：13 字节头（5 字节 props + 8 字节原始长度）+ 压缩流。
 */
typedef VOID *(*PISTA_LZMA_ALLOC)(CONST VOID *Context, UINTN Size);
typedef VOID  (*PISTA_LZMA_FREE)(CONST VOID *Context, VOID *Address);

typedef struct {
  PISTA_LZMA_ALLOC    Alloc;
  PISTA_LZMA_FREE     Free;
} PISTA_LZMA_ISZALLOC;

extern int
LzmaDecode (
  UINT8               *Dest,
  UINTN               *DestLen,
  CONST UINT8         *Src,
  UINTN               *SrcLen,
  CONST UINT8         *PropData,
  UINT32               PropSize,
  int                  FinishMode,
  int                 *Status,
  CONST PISTA_LZMA_ISZALLOC  *Alloc
  );

#define PISTA_LZMA_HEADER_SIZE   13
#define PISTA_LZMA_PROPS_SIZE    5
#define PISTA_LZMA_FINISH_END    1
#define PISTA_LZMA_OK            0

STATIC CONST EFI_GUID  mPistaPayloadFvNameGuid = PISTA_PAYLOAD_FV_NAME_GUID;
STATIC CONST EFI_GUID  mPistaKernelFileGuid    = PISTA_KERNEL_FILE_GUID;
STATIC CONST EFI_GUID  mPistaDtbFileGuid       = PISTA_DTB_FILE_GUID;

/**
  打印一个 EFI 状态；失败时附带人话解释。
**/
STATIC
VOID
PrintStatus (
  IN CONST CHAR16  *What,
  IN EFI_STATUS     Status,
  IN CONST CHAR8   *Hint OPTIONAL
  )
{
  Print (L"  %-28s: %r\n", What, Status);
  if (EFI_ERROR (Status) && (Hint != NULL)) {
    Print (L"      -> %a\n", Hint);
  }
}

/**
  在设备路径里找 MEDIA_PIWG_FW_VOL_DP 节点，取出 FvName 与期望值比较。
**/
STATIC
BOOLEAN
FvDevicePathMatches (
  IN EFI_DEVICE_PATH_PROTOCOL  *DevicePath,
  IN CONST EFI_GUID            *FvName
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Node;

  if (DevicePath == NULL) {
    return FALSE;
  }

  for (Node = DevicePath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == MEDIA_DEVICE_PATH) &&
        (DevicePathSubType (Node) == MEDIA_PIWG_FW_VOL_DP) &&
        (DevicePathNodeLength (Node) >= sizeof (MEDIA_FW_VOL_DEVICE_PATH)))
    {
      if (CompareGuid (&((MEDIA_FW_VOL_DEVICE_PATH *)Node)->FvName, FvName)) {
        return TRUE;
      }
    }
  }

  return FALSE;
}

/**
  在所有已注册的 FirmwareVolume2 句柄里，按 FvNameGuid 找负载卷。
**/
STATIC
EFI_STATUS
FindPayloadFvHandle (
  IN  CONST EFI_GUID                  *FvName,
  OUT EFI_HANDLE                      *FvHandle,
  OUT EFI_FIRMWARE_VOLUME2_PROTOCOL  **Fv2
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  *Handles = NULL;
  UINTN        Count   = 0;
  UINTN        Index;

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
    EFI_DEVICE_PATH_PROTOCOL       *DevicePath = NULL;
    EFI_FIRMWARE_VOLUME2_PROTOCOL  *Protocol   = NULL;

    Status = gBS->HandleProtocol (Handles[Index], &gEfiDevicePathProtocolGuid, (VOID **)&DevicePath);
    if (EFI_ERROR (Status)) {
      continue;
    }

    if (!FvDevicePathMatches (DevicePath, FvName)) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Index], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Protocol);
    if (EFI_ERROR (Status)) {
      continue;
    }

    *FvHandle = Handles[Index];
    *Fv2      = Protocol;
    FreePool (Handles);
    return EFI_SUCCESS;
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

/**
  校验 FV 头并（必要时）注册负载卷。

  负载卷不在 PEI 的 FV HOB 里，DxeCore 不会自动发现它。第一次使用时调用
  gDS->ProcessFirmwareVolume()，DxeCore 在缓冲上装 FVB → 触发 FV2 协议安装；
  之后每次启动直接按 FvNameGuid 复用。
**/
STATIC
EFI_STATUS
OpenPayloadFv (
  OUT EFI_HANDLE                      *FvHandle,
  OUT EFI_FIRMWARE_VOLUME2_PROTOCOL  **Fv2
  )
{
  EFI_STATUS                      Status;
  EFI_FIRMWARE_VOLUME_HEADER     *Header;
  EFI_FIRMWARE_VOLUME_EXT_HEADER *ExtHeader;
  UINT64                          FvBase;
  UINT64                          FdBase;
  UINT64                          FdEnd;

  FdBase = PcdGet64 (PcdFdBaseAddress);
  FdEnd  = FdBase + PcdGet32 (PcdFdSize);
  FvBase = PcdGet64 (PcdFvBaseAddress) + PcdGet32 (PcdFvSize);

  Print (L"FD        : 0x%lx - 0x%lx (%d MB)\n", FdBase, FdEnd, (UINTN)(PcdGet32 (PcdFdSize) >> 20));
  Print (L"Payload FV: 0x%lx\n", FvBase);

  /*
   * BootShim 在 FD 真正的尾部（+FdSize-0x10，3 MB FD 即 +0x2FFFF0）写了载荷的运行地址：
   *   magic 'PFLT' @ +FdSize-0x10, payload ptr @ +FdSize-0x08
   * （m58/m58a 误用 +0x2FFF0，会踩坏 FVMAIN_COMPACT 的 LZMA 数据。）
   * 载荷跟着 boot 镜像被 ABL 放在它自己的内核地址，Mu 通过 MemoryMapLib 的
   * Kernel_Load 窗口（0xA8000000 + 32 MB）才能读；地址不在窗口内就不碰，
   * 避免读未映射内存把 Mu 打死。
   */
  {
    UINT64  Slot = FdEnd - 0x10;

    if (*(UINT64 *)(UINTN)Slot != 0x544C4650ULL) {
      /*
       * 没有 BootShim 记录 → 不再盲读 FD 之后的地址（0xA7400000 起在内存图里
       * 没有描述，读它会直接把 Mu 打死）。只有 FD 本身就包含载荷卷的旧布局
       * （FD > 主 FV）才继续往下找。
       */
      if (FvBase >= FdEnd) {
        Print (L"未找到 BootShim 记录（PFLT），且 FD 内无载荷卷 → 负载卷不可用\n");
        return EFI_NOT_FOUND;
      }
    } else {
      UINT64  Ptr = *(UINT64 *)(UINTN)(Slot + 8);

      Print (L"BootShim 记录载荷地址: 0x%lx\n", Ptr);
      /* 整个载荷卷（最多 0xD00000 + 0x70 探测余量）都要落在窗口内 */
      if ((Ptr >= 0xA8000000ULL) && ((Ptr + 0xD00000ULL + 0x70ULL) <= 0xAA000000ULL)) {
        FvBase = Ptr;
      } else {
        Print (L"  该地址不在 Kernel_Load 窗口(0xA8000000-0xAA000000)，不读取\n");
        return EFI_NOT_FOUND;
      }
    }
  }

  /*
   * 兼容两种旧布局：载荷紧跟在 FD 之后（FvBase 或 +0x70）。
   */
  {
    UINTN  Offset;

    for (Offset = 0; Offset <= 0x70; Offset += 0x70) {
      EFI_FIRMWARE_VOLUME_HEADER      *Candidate;
      EFI_FIRMWARE_VOLUME_EXT_HEADER  *CandidateExt;

      Candidate = (EFI_FIRMWARE_VOLUME_HEADER *)(UINTN)(FvBase + Offset);
      if (Candidate->Signature != EFI_FVH_SIGNATURE) {
        continue;
      }

      if ((Candidate->Revision < 2) || (Candidate->ExtHeaderOffset == 0)) {
        continue;
      }

      CandidateExt = (EFI_FIRMWARE_VOLUME_EXT_HEADER *)((UINT8 *)Candidate + Candidate->ExtHeaderOffset);
      if (CompareGuid (&CandidateExt->FvName, &mPistaPayloadFvNameGuid)) {
        FvBase += Offset;
        Print (L"  负载卷实际在 0x%lx（偏移 0x%x）\n", FvBase, (UINTN)Offset);
        break;
      }
    }
  }

  if ((FvBase + sizeof (EFI_FIRMWARE_VOLUME_HEADER) > FdEnd) || (FvBase < FdBase)) {
    Print (L"  负载卷地址超出 FD 范围，检查 pista.fdf 的 PAYLOAD_FV_SIZE 与 toml 的 size\n");
    return EFI_NOT_FOUND;
  }

  Header = (EFI_FIRMWARE_VOLUME_HEADER *)(UINTN)FvBase;
  if (Header->Signature != EFI_FVH_SIGNATURE) {
    Print (L"  该地址没有 FV 头（0x%08x，应为 0x%08x）\n", Header->Signature, EFI_FVH_SIGNATURE);
    Print (L"  -> 固件里没有内嵌内核：先跑 tools/sync_payload.py 再重编\n");
    return EFI_NOT_FOUND;
  }

  if ((Header->FvLength < sizeof (EFI_FIRMWARE_VOLUME_HEADER)) ||
      (FvBase + Header->FvLength > FdEnd))
  {
    Print (L"  FV 长度非法: 0x%lx\n", Header->FvLength);
    return EFI_VOLUME_CORRUPTED;
  }

  if ((Header->Revision >= 2) && (Header->ExtHeaderOffset != 0)) {
    ExtHeader = (EFI_FIRMWARE_VOLUME_EXT_HEADER *)((UINT8 *)Header + Header->ExtHeaderOffset);
    if (!CompareGuid (&ExtHeader->FvName, &mPistaPayloadFvNameGuid)) {
      Print (L"  FV 名字不匹配：%g\n", &ExtHeader->FvName);
      return EFI_NOT_FOUND;
    }

    Print (L"  找到负载卷：length=0x%lx, FvName=%g\n", Header->FvLength, &ExtHeader->FvName);
  } else {
    Print (L"  负载卷没有扩展头（FvNameGuid 丢失）\n");
    return EFI_NOT_FOUND;
  }

  Status = FindPayloadFvHandle (&mPistaPayloadFvNameGuid, FvHandle, Fv2);
  if (!EFI_ERROR (Status)) {
    Print (L"  复用已注册的 FV2 句柄 %p\n", *FvHandle);
    return EFI_SUCCESS;
  }

  Print (L"  注册负载卷到 DXE（gDS->ProcessFirmwareVolume）...\n");
  Status = gDS->ProcessFirmwareVolume ((VOID *)(UINTN)FvBase, (UINTN)Header->FvLength, FvHandle);
  PrintStatus (L"ProcessFirmwareVolume", Status, "FV 头损坏或已被其它驱动处理过");

  Status = gBS->HandleProtocol (*FvHandle, &gEfiFirmwareVolume2ProtocolGuid, (VOID **)Fv2);
  PrintStatus (L"HandleProtocol(FV2)", Status, NULL);
  return Status;
}

/**
  从负载卷里取一个段（ReadSection 会自己分配 Buffer）。
**/
STATIC
EFI_STATUS
ReadPayloadSection (
  IN  EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv,
  IN  CONST EFI_GUID                 *FileGuid,
  IN  EFI_SECTION_TYPE                SectionType,
  OUT VOID                          **Buffer,
  OUT UINTN                          *Size
  )
{
  UINT32  AuthStatus = 0;

  *Buffer = NULL;
  *Size   = 0;

  return Fv->ReadSection (Fv, FileGuid, SectionType, 0, Buffer, Size, &AuthStatus);
}

/**
  打印负载卷里的文件清单（诊断用）。
**/
STATIC
VOID
DumpPayloadFiles (
  IN EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv
  )
{
  EFI_STATUS             Status;
  VOID                  *Key = NULL;
  EFI_FV_FILETYPE        Type;
  EFI_GUID               NameGuid;
  EFI_FV_FILE_ATTRIBUTES Attributes;
  UINTN                  Size;
  UINTN                  Count = 0;

  Key = AllocateZeroPool (Fv->KeySize);
  if (Key == NULL) {
    return;
  }

  Print (L"  文件清单:\n");
  for ( ; ;) {
    Type   = EFI_FV_FILETYPE_ALL;
    Status = Fv->GetNextFile (Fv, Key, &Type, &NameGuid, &Attributes, &Size);
    if (EFI_ERROR (Status)) {
      break;
    }

    Print (L"    [%d] type=0x%02x size=%8d  %g\n", Count++, Type, Size, &NameGuid);
  }

  Print (L"    共 %d 个文件\n", Count);
  FreePool (Key);
}

STATIC
VOID *
EFIAPI
LzmaAlloc (
  IN CONST VOID  *Context,
  IN UINTN        Size
  )
{
  return AllocatePool (Size);
}

STATIC
VOID
EFIAPI
LzmaFree (
  IN CONST VOID  *Context,
  IN VOID        *Address
  )
{
  if (Address != NULL) {
    FreePool (Address);
  }
}

STATIC CONST PISTA_LZMA_ISZALLOC  mLzmaAlloc = { LzmaAlloc, LzmaFree };

/**
  把负载卷里的 LZMA-alone 流解成内核 Image。
**/
STATIC
EFI_STATUS
DecompressKernel (
  IN  CONST UINT8  *Lzma,
  IN  UINTN         LzmaSize,
  OUT VOID        **Kernel,
  OUT UINTN        *KernelSize
  )
{
  UINT64  DecodedSize;
  UINTN   DestLen;
  UINTN   SrcLen;
  int     Status;
  int     Result;
  VOID   *Dest;

  *Kernel     = NULL;
  *KernelSize = 0;

  if (LzmaSize < PISTA_LZMA_HEADER_SIZE) {
    Print (L"  LZMA 流太小: %d\n", LzmaSize);
    return EFI_LOAD_ERROR;
  }

  DecodedSize = ReadUnaligned64 (Lzma + PISTA_LZMA_PROPS_SIZE);
  if (DecodedSize == MAX_UINT64) {
    /* liblzma 在“长度未知”时写全 F，此时按上限分配，以解压结果为准 */
    DecodedSize = PISTA_KERNEL_MAX_SIZE;
  }

  if ((DecodedSize == 0) || (DecodedSize > PISTA_KERNEL_MAX_SIZE)) {
    Print (L"  LZMA 头里的原始长度非法: 0x%lx\n", DecodedSize);
    return EFI_LOAD_ERROR;
  }

  Dest = AllocatePool ((UINTN)DecodedSize);
  if (Dest == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  DestLen = (UINTN)DecodedSize;
  SrcLen  = LzmaSize - PISTA_LZMA_HEADER_SIZE;

  Result = LzmaDecode (
             Dest,
             &DestLen,
             Lzma + PISTA_LZMA_HEADER_SIZE,
             &SrcLen,
             Lzma,
             PISTA_LZMA_PROPS_SIZE,
             PISTA_LZMA_FINISH_END,
             &Status,
             &mLzmaAlloc
             );

  if ((Result != PISTA_LZMA_OK) || (DestLen == 0) || (DestLen > (UINTN)DecodedSize)) {
    Print (L"  LZMA 解压失败: result=%d, 解出 %d/%d 字节\n", Result, DestLen, (UINTN)DecodedSize);
    FreePool (Dest);
    return EFI_VOLUME_CORRUPTED;
  }

  Print (L"  LZMA -> %d 字节 (压缩率 %d%%)\n", DestLen, (UINTN)(LzmaSize * 100 / DestLen));
  *Kernel     = Dest;
  *KernelSize = DestLen;
  return EFI_SUCCESS;
}

/**
  校验 arm64 Image 头；同时给 PE 打上 NX_COMPAT。
**/
STATIC
EFI_STATUS
ValidateKernelImage (
  IN OUT VOID   *Image,
  IN     UINTN   Size
  )
{
  EFI_IMAGE_DOS_HEADER    *Dos;
  EFI_IMAGE_NT_HEADERS64  *Nt;
  UINT32                   ImageSize;
  UINT64                   TextOffset;

  if (Size < 0x100) {
    Print (L"  内核太小: %d\n", Size);
    return EFI_LOAD_ERROR;
  }

  ImageSize  = *(UINT32 *)((UINT8 *)Image + PISTA_ARM64_IMAGE_SIZE);
  TextOffset = *(UINT64 *)((UINT8 *)Image + PISTA_ARM64_TEXT_OFFSET);

  Print (L"  Image: %d bytes, text_offset=0x%lx, image_size=0x%x\n", Size, TextOffset, ImageSize);

  if (*(UINT32 *)((UINT8 *)Image + 0x38) != PISTA_ARM64_IMAGE_MAGIC) {
    Print (L"  缺少 arm64 Image magic（0x38 处应为 \"ARM\\x64\"）\n");
    return EFI_LOAD_ERROR;
  }

  if ((ImageSize > Size) || (ImageSize == 0)) {
    Print (L"  image_size 与文件长度不符\n");
    return EFI_LOAD_ERROR;
  }

  Dos = (EFI_IMAGE_DOS_HEADER *)Image;
  if ((Dos->e_magic != EFI_IMAGE_DOS_SIGNATURE) || (Dos->e_lfanew == 0) ||
      ((UINTN)Dos->e_lfanew + sizeof (EFI_IMAGE_NT_HEADERS64) > Size))
  {
    Print (L"  没有 PE 头：此内核没编 EFI stub，内嵌启动需要 CONFIG_EFI_STUB=y\n");
    return EFI_UNSUPPORTED;
  }

  Nt = (EFI_IMAGE_NT_HEADERS64 *)((UINT8 *)Image + Dos->e_lfanew);
  if ((Nt->Signature != EFI_IMAGE_NT_SIGNATURE) ||
      (Nt->FileHeader.Machine != IMAGE_FILE_MACHINE_ARM64))
  {
    Print (L"  PE 头异常：Signature=0x%x Machine=0x%x\n", Nt->Signature, Nt->FileHeader.Machine);
    return EFI_UNSUPPORTED;
  }

  Print (L"  PE: sections=%d, subsystem=%d, dllchar=0x%x, entry=0x%x\n",
         Nt->FileHeader.NumberOfSections,
         Nt->OptionalHeader.Subsystem,
         Nt->OptionalHeader.DllCharacteristics,
         Nt->OptionalHeader.AddressOfEntryPoint);

  if ((Nt->OptionalHeader.DllCharacteristics & IMAGE_DLLCHARACTERISTICS_NX_COMPAT) == 0) {
    Print (L"  补 NX_COMPAT 标志（Mu memory protection 要求）\n");
    Nt->OptionalHeader.DllCharacteristics |= IMAGE_DLLCHARACTERISTICS_NX_COMPAT;
  }

  return EFI_SUCCESS;
}

/**
  校验 FDT。
**/
STATIC
EFI_STATUS
ValidateDtb (
  IN VOID   *Dtb,
  IN UINTN   Size
  )
{
  UINT32  Magic;

  if (Size < 0x40) {
    Print (L"  DTB 太小: %d\n", Size);
    return EFI_LOAD_ERROR;
  }

  Magic = SwapBytes32 (*(UINT32 *)Dtb);
  if (Magic != PISTA_FDT_MAGIC) {
    Print (L"  DTB magic 错误: 0x%08x\n", Magic);
    return EFI_LOAD_ERROR;
  }

  Print (L"  DTB: %d bytes, version=%d\n", Size, SwapBytes32 (*(UINT32 *)((UINT8 *)Dtb + 0x14)));
  return EFI_SUCCESS;
}

/**
  把 DTB 装进配置表（Linux EFI stub 按这个 GUID 找 FDT）。
**/
STATIC
EFI_STATUS
InstallFdtTable (
  IN  VOID   *Dtb,
  IN  UINTN   Size,
  OUT VOID  **Copy
  )
{
  EFI_STATUS  Status;
  VOID       *Existing = NULL;

  *Copy = NULL;

  if (!EFI_ERROR (EfiGetSystemConfigurationTable (&gFdtTableGuid, &Existing)) && (Existing != NULL)) {
    Print (L"  已有 FDT 配置表 @ %p（DtPlatformDxe），本应用替换成负载卷 DTB\n", Existing);
  }

  *Copy = AllocatePages (EFI_SIZE_TO_PAGES (Size));
  if (*Copy == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (*Copy, Dtb, Size);

  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, *Copy);
  PrintStatus (L"InstallConfigurationTable", Status, NULL);
  return Status;
}

/**
  给固件卷里的文件造设备路径：<FV 设备路径> + PIWG FW FILE + END。
**/
STATIC
EFI_DEVICE_PATH_PROTOCOL *
BuildFvFileDevicePath (
  IN EFI_HANDLE      FvHandle,
  IN CONST EFI_GUID *FileGuid
  )
{
  EFI_STATUS                         Status;
  EFI_DEVICE_PATH_PROTOCOL          *FvDevicePath = NULL;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH  FileNode;
  EFI_DEVICE_PATH_PROTOCOL          *EndNode;
  EFI_DEVICE_PATH_PROTOCOL          *Tmp;
  EFI_DEVICE_PATH_PROTOCOL          *Result;

  Status = gBS->HandleProtocol (FvHandle, &gEfiDevicePathProtocolGuid, (VOID **)&FvDevicePath);
  if (EFI_ERROR (Status) || (FvDevicePath == NULL)) {
    return NULL;
  }

  ZeroMem (&FileNode, sizeof (FileNode));
  FileNode.Header.Type    = MEDIA_DEVICE_PATH;
  FileNode.Header.SubType = MEDIA_PIWG_FW_FILE_DP;
  SetDevicePathNodeLength (&FileNode.Header, sizeof (FileNode));
  CopyGuid (&FileNode.FvFileName, FileGuid);

  Tmp = AppendDevicePathNode (FvDevicePath, (EFI_DEVICE_PATH_PROTOCOL *)&FileNode);
  if (Tmp == NULL) {
    return NULL;
  }

  EndNode = AllocatePool (sizeof (EFI_DEVICE_PATH_PROTOCOL));
  if (EndNode == NULL) {
    FreePool (Tmp);
    return NULL;
  }

  EndNode->Type    = END_DEVICE_PATH_TYPE;
  EndNode->SubType = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  SetDevicePathNodeLength (EndNode, sizeof (EFI_DEVICE_PATH_PROTOCOL));

  Result = AppendDevicePathNode (Tmp, EndNode);
  FreePool (Tmp);
  FreePool (EndNode);
  return Result;
}

/**
  走 EFI stub：LoadImage(内嵌镜像) + StartImage。
**/
STATIC
EFI_STATUS
BootViaEfiStub (
  IN EFI_HANDLE    FvHandle,
  IN VOID         *Kernel,
  IN UINTN         KernelSize,
  IN CONST CHAR8  *CmdLine
  )
{
  EFI_STATUS                 Status;
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  EFI_HANDLE                 KernelHandle = NULL;
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage;

  Dp = BuildFvFileDevicePath (FvHandle, &mPistaKernelFileGuid);
  if (Dp == NULL) {
    Print (L"  造不出内核设备路径\n");
    return EFI_OUT_OF_RESOURCES;
  }

  Print (L"\nLoadImage(内核 %d bytes)...\n", KernelSize);
  Status = gBS->LoadImage (FALSE, gImageHandle, Dp, Kernel, KernelSize, &KernelHandle);
  PrintStatus (L"LoadImage", Status, "被安全策略拒绝或不是可加载 PE");

  if (EFI_ERROR (Status)) {
    FreePool (Dp);
    return Status;
  }

  if (!EFI_ERROR (gBS->HandleProtocol (KernelHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedImage)) &&
      (CmdLine != NULL))
  {
    LoadedImage->LoadOptions = AllocateCopyPool (AsciiStrSize (CmdLine), (VOID *)CmdLine);
    if (LoadedImage->LoadOptions != NULL) {
      LoadedImage->LoadOptionsSize = (UINT32)AsciiStrSize (CmdLine);
      Print (L"内核命令行: %a\n", CmdLine);
    }
  }

  Print (L"StartImage(内核)... 之后由内核 EFI stub 接管\n");
  Status = gBS->StartImage (KernelHandle, NULL, NULL);
  PrintStatus (L"StartImage", Status, "内核 stub 返回了（通常已经 panic/重启）");

  return Status;
}

/**
  打印内存图概要：确认有足够 EfiConventionalMemory 给内核。
**/
STATIC
VOID
DumpMemoryMap (
  VOID
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize = 0;
  UINTN                  MapKey;
  UINTN                  DescSize;
  UINT32                 DescVersion;
  EFI_MEMORY_DESCRIPTOR *Map = NULL;
  EFI_MEMORY_DESCRIPTOR *Desc;
  UINTN                  Index;
  UINTN                  Count = 0;
  UINT64                 Total = 0;
  UINT64                 MaxEnd = 0;

  Status = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSize, &DescVersion);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  MapSize += 2 * DescSize;
  Map      = AllocatePool (MapSize);
  if (Map == NULL) {
    return;
  }

  if (EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSize, &DescVersion))) {
    FreePool (Map);
    return;
  }

  Count = MapSize / DescSize;
  Desc  = Map;
  for (Index = 0; Index < Count; Index++) {
    UINT64 Base = Desc->PhysicalStart;
    UINT64 End  = Base + MultU64x64 (Desc->NumberOfPages, EFI_PAGE_SIZE);

    if (End > MaxEnd) {
      MaxEnd = End;
    }

    if (Desc->Type == EfiConventionalMemory) {
      Total += End - Base;
    }

    Desc = NEXT_MEMORY_DESCRIPTOR (Desc, DescSize);
  }

  Print (L"\n内存图: %d 段, conventional 共 %d MB, RAM 顶端 0x%lx\n",
         Count, (UINTN)(Total >> 20), MaxEnd);
  FreePool (Map);
}

/**
  解析命令行参数（UEFI 应用拿到的 LoadOptions 是 CHAR16 串）。
**/
STATIC
VOID
ParseOptions (
  IN  EFI_HANDLE  ImageHandle,
  OUT BOOLEAN    *InfoOnly,
  OUT CHAR8     **CmdLine
  )
{
  EFI_LOADED_IMAGE_PROTOCOL  *Self = NULL;
  CHAR16                     *Opt;
  CHAR16                     *P;
  UINTN                       Index;
  CHAR8                      *Ascii;
  UINTN                       Len;

  *InfoOnly = FALSE;
  *CmdLine  = NULL;

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Self)) ||
      (Self->LoadOptions == NULL) || (Self->LoadOptionsSize == 0))
  {
    return;
  }

  Opt = (CHAR16 *)Self->LoadOptions;
  Print (L"参数: %s\n", Opt);

  if (StrStr (Opt, L"-info") != NULL) {
    *InfoOnly = TRUE;
  }

  P = StrStr (Opt, L"-cmdline=");
  if (P == NULL) {
    return;
  }

  P += 9;
  Index = 0;
  while ((P[Index] != L'\0') && (P[Index] != L' ') && (Index < PISTA_CMDLINE_MAX - 1)) {
    Index++;
  }

  Len   = Index;
  Ascii = AllocateZeroPool (Len + 1);
  if (Ascii == NULL) {
    return;
  }

  for (Index = 0; Index < Len; Index++) {
    Ascii[Index] = (CHAR8)(P[Index] & 0x7F);
  }

  *CmdLine = Ascii;
}

/**
  入口。
**/
EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                     Status;
  EFI_HANDLE                     FvHandle = NULL;
  EFI_FIRMWARE_VOLUME2_PROTOCOL *Fv2      = NULL;
  VOID                          *KernelLzma = NULL;
  UINTN                          LzmaSize   = 0;
  VOID                          *Kernel     = NULL;
  UINTN                          KernelSize = 0;
  VOID                          *Dtb        = NULL;
  UINTN                          DtbSize    = 0;
  VOID                          *DtbCopy    = NULL;
  BOOLEAN                        InfoOnly   = FALSE;
  CHAR8                         *CmdLine    = NULL;

  Print (L"\n");
  Print (L"==========================================\n");
  Print (L" Pista Linux Loader (embedded FV payload)\n");
  Print (L"==========================================\n");

  ParseOptions (ImageHandle, &InfoOnly, &CmdLine);
  DumpMemoryMap ();

  Status = OpenPayloadFv (&FvHandle, &Fv2);
  if (EFI_ERROR (Status)) {
    Print (L"\n负载卷不可用: %r\n", Status);
    goto Done;
  }

  if (InfoOnly) {
    DumpPayloadFiles (Fv2);
  }

  Status = ReadPayloadSection (Fv2, &mPistaKernelFileGuid, EFI_SECTION_RAW, &KernelLzma, &LzmaSize);
  PrintStatus (L"读内核 (LZMA)", Status, "负载卷里没有该文件/段");
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Print (L"  LZMA 流: %d 字节\n", LzmaSize);
  Status = DecompressKernel (KernelLzma, LzmaSize, &Kernel, &KernelSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = ReadPayloadSection (Fv2, &mPistaDtbFileGuid, EFI_SECTION_RAW, &Dtb, &DtbSize);
  PrintStatus (L"读 DTB (SECTION_RAW)", Status, "负载卷里没有 DTB");
  if (EFI_ERROR (Status) || (DtbSize > PISTA_DTB_MAX_SIZE)) {
    goto Done;
  }

  Status = ValidateKernelImage (Kernel, KernelSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = ValidateDtb (Dtb, DtbSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = InstallFdtTable (Dtb, DtbSize, &DtbCopy);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  if (InfoOnly) {
    Print (L"\n-info: 到此为止，不启动内核\n");
    Status = EFI_SUCCESS;
    goto Done;
  }

  Status = BootViaEfiStub (FvHandle, Kernel, KernelSize, CmdLine);

Done:
  if (KernelLzma != NULL) {
    FreePool (KernelLzma);
  }

  if (Kernel != NULL) {
    FreePool (Kernel);
  }

  if (Dtb != NULL) {
    FreePool (Dtb);
  }

  if (CmdLine != NULL) {
    FreePool (CmdLine);
  }

  if (EFI_ERROR (Status)) {
    Print (L"\n启动失败: %r\n", Status);
    Print (L"排错: 1) LinuxLoaderApp -info  2) adb shell cat /sys/fs/pstore/pmsg-ramoops-*\n");
  }

  return Status;
}
