/** @file
  AndroidBoot - Boot stock/custom Android 15 (GKI 6.6 ARM64) directly from UEFI without switching slots.

  Flow (exact same ARM64 Linux boot protocol as Qualcomm ABL):
    1. BootShim.S preserves ABL's live FDT (with DTBO overlays, full 12/16 GB /memory,
       /reserved-memory, /chosen/bootargs, /chosen/linux,initrd-* + bootconfig) at 0xB7C00000,
       and (when packed as all-in-one image) preserves the uncompressed embedded Android kernel
       in-place or at 0xA8000000, writing PISTA_ABL_HANDOFF at 0xA73FFFD0.
    2. AndroidBoot searches read-only for the Android kernel Image in priority order:
       (1) Any FAT/ESP: \android\boot.img, \boot\android_boot.img, \android\Image, \android\Image.efi
       (2) Embedded raw ARM64 kernel inside Mu-pista-android.img ("PISTAKRN", uncompressed, CRC32 checked)
       (3) UFS GPT: boot_<active_slot> then boot_<other_slot> (ANDROID! v3/v4, kernel_size >= 16 MB;
           automatically skips UEFI images and never switches A/B slots).
    3. Loads kernel into 2 MB-aligned Kernel Reserv region (0xA8000000..0xB7C00000, avoiding initrd),
       zeroes BSS tail, flushes caches, calls ExitBootServices() (triggers ScmExitBootServicesHandler),
       disables MMU/caches, and jumps to KernelEntry with x0 = ABL FDT physical address.
**/

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/FdtLib.h>
#include <Library/FileHandleLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>

extern EFI_GUID gEfiPartitionRecordGuid;

#define PISTA_ABL_HANDOFF_ADDR   0xA73FFFC0ULL
#define PISTA_ABL_HANDOFF_MAGIC  0x5444464154534950ULL  // "PISTAFDT"
#define PISTA_EMB_KERNEL_MAGIC   0x4E524B4154534950ULL  // "PISTAKRN"
#define PISTA_EMB_FLAG_RAW       0ULL

// MemoryMapLib "Kernel" Reserv region:
//   0xA8000000..0xB7C00000 (252 MB) = kernel target (+ embedded raw kernel in-place or @ 0xA8000000)
//   0xB7C00000..0xB8000000 (  4 MB) = ABL live FDT backup
#define PISTA_KERNEL_REGION_BASE 0xA8000000ULL
#define PISTA_KERNEL_REGION_END  0xB7C00000ULL

#define ANDROID_BOOT_PAGE_SIZE   4096U
#define ANDROID_MIN_KERNEL_SIZE  (16U * 1024U * 1024U)
#define ANDROID_MAX_KERNEL_SIZE  (96U * 1024U * 1024U)

#pragma pack(1)
typedef struct {
  UINT64  Magic;
  UINT64  OrigFdtAddr;
  UINT64  SavedFdtAddr;
  UINT64  SavedFdtSize;
  UINT64  EmbKrnAddr;
  UINT64  EmbKrnTotal;
  UINT64  OrigPayloadAddr;
  UINT64  Reserved;
} PISTA_ABL_HANDOFF;

typedef struct {
  UINT64  Magic;          // "PISTAKRN"
  UINT64  Flags;          // low32: 0 = raw uncompressed; high32: CRC32 of raw kernel
  UINT64  RawSize;        // uncompressed ARM64 Image size
  UINT64  PayloadSize;    // payload bytes following this 32-byte header (== RawSize)
} PISTA_EMB_KERNEL_HDR;

typedef struct {
  CHAR8   Magic[8];       // "ANDROID!"
  UINT32  KernelSize;
  UINT32  RamdiskSize;
  UINT32  OsVersion;
  UINT32  HeaderSize;
  UINT32  Reserved[4];
  UINT32  HeaderVersion;  // 3 or 4
  CHAR8   Cmdline[1536];
} ANDROID_BOOT_HDR_V34;

typedef struct {
  UINT32  Code0;
  UINT32  Code1;
  UINT64  TextOffset;
  UINT64  ImageSize;
  UINT64  Flags;
  UINT64  Res2;
  UINT64  Res3;
  UINT64  Res4;
  UINT32  Magic;          // 0x644D5241 ("ARM\x64")
  UINT32  Res5;
} ARM64_IMAGE_HDR;
#pragma pack()

#define ARM64_IMAGE_MAGIC  0x644D5241U

VOID
EFIAPI
PistaJumpToLinux (
  IN UINT64  KernelEntry,
  IN UINT64  FdtAddr
  );

STATIC
UINT64
ReadFdtUintProp (
  IN CONST VOID  *Fdt,
  IN INT32        NodeOffset,
  IN CONST CHAR8 *PropName
  )
{
  INT32       Len  = 0;
  CONST VOID *Prop = FdtGetProp (Fdt, NodeOffset, PropName, &Len);

  if (Prop == NULL) {
    return 0;
  }

  if (Len == 8) {
    UINT64 Val;
    CopyMem (&Val, Prop, 8);
    return Fdt64ToCpu (Val);
  }

  if (Len == 4) {
    UINT32 Val;
    CopyMem (&Val, Prop, 4);
    return (UINT64)Fdt32ToCpu (Val);
  }

  return 0;
}

STATIC
BOOLEAN
RangesOverlap (
  IN UINT64 AStart,
  IN UINT64 AEnd,
  IN UINT64 BStart,
  IN UINT64 BEnd
  )
{
  if ((AStart >= AEnd) || (BStart >= BEnd)) {
    return FALSE;
  }
  return (AStart < BEnd) && (BStart < AEnd);
}

STATIC
BOOLEAN
IsValidArm64Kernel (
  IN  CONST VOID *Buf,
  IN  UINTN       BufSize,
  OUT UINT64     *TextOffset,
  OUT UINT64     *ImageSize
  )
{
  CONST ARM64_IMAGE_HDR *Hdr;

  if ((Buf == NULL) || (BufSize < sizeof (ARM64_IMAGE_HDR))) {
    return FALSE;
  }

  Hdr = (CONST ARM64_IMAGE_HDR *)Buf;
  if (Hdr->Magic != ARM64_IMAGE_MAGIC) {
    return FALSE;
  }

  *TextOffset = Hdr->TextOffset;
  *ImageSize  = (Hdr->ImageSize >= BufSize) ? Hdr->ImageSize : (UINT64)BufSize;
  return TRUE;
}

STATIC
EFI_STATUS
LoadKernelFromEmbedded (
  IN  CONST PISTA_ABL_HANDOFF *Handoff,
  OUT VOID                   **KernelBuf,
  OUT UINTN                   *KernelSize,
  OUT BOOLEAN                 *NeedFree,
  OUT CHAR16                  *SourceDesc,
  IN  UINTN                    SourceDescBytes
  )
{
  CONST PISTA_EMB_KERNEL_HDR *Hdr;
  CONST UINT8                *Payload;
  UINT32                      Mode;
  UINT32                      ExpectedCrc;
  UINT32                      ActualCrc = 0;
  UINT64                      TxtOff, ImgSz;

  *KernelBuf  = NULL;
  *KernelSize = 0;
  *NeedFree   = FALSE;

  if ((Handoff->EmbKrnAddr == 0) || (Handoff->EmbKrnTotal < sizeof (PISTA_EMB_KERNEL_HDR) + ANDROID_MIN_KERNEL_SIZE)) {
    return EFI_NOT_FOUND;
  }

  Hdr = (CONST PISTA_EMB_KERNEL_HDR *)(UINTN)Handoff->EmbKrnAddr;
  if (Hdr->Magic != PISTA_EMB_KERNEL_MAGIC) {
    return EFI_NOT_FOUND;
  }

  Mode = (UINT32)(Hdr->Flags & 0xFFFFFFFFULL);
  if ((Mode != PISTA_EMB_FLAG_RAW) ||
      (Hdr->RawSize < ANDROID_MIN_KERNEL_SIZE) ||
      (Hdr->RawSize > ANDROID_MAX_KERNEL_SIZE) ||
      (Hdr->PayloadSize != Hdr->RawSize) ||
      (sizeof (PISTA_EMB_KERNEL_HDR) + Hdr->PayloadSize > Handoff->EmbKrnTotal))
  {
    Print (L"  [!] Embedded kernel header invalid (mode=%u raw=%lu payload=%lu)\n",
           Mode, Hdr->RawSize, Hdr->PayloadSize);
    return EFI_LOAD_ERROR;
  }

  Payload = (CONST UINT8 *)(Hdr + 1);
  if (!IsValidArm64Kernel (Payload, (UINTN)Hdr->RawSize, &TxtOff, &ImgSz)) {
    Print (L"  [!] Embedded kernel missing ARM64 magic\n");
    return EFI_LOAD_ERROR;
  }

  ExpectedCrc = (UINT32)(Hdr->Flags >> 32);
  if (ExpectedCrc != 0) {
    gBS->CalculateCrc32 ((VOID *)Payload, (UINTN)Hdr->RawSize, &ActualCrc);
    if (ActualCrc != ExpectedCrc) {
      Print (L"  [!] Embedded kernel CRC32 mismatch: got=0x%08x exp=0x%08x\n", ActualCrc, ExpectedCrc);
      return EFI_VOLUME_CORRUPTED;
    }
    Print (L"  [+] Embedded raw kernel CRC32 OK (0x%08x @0x%lx)\n", ActualCrc, Handoff->EmbKrnAddr);
  }

  // Zero-copy direct pointer (CopyMem handles overlap when moving into KernelEntry)
  *KernelBuf  = (VOID *)Payload;
  *KernelSize = (UINTN)Hdr->RawSize;
  *NeedFree   = FALSE;
  UnicodeSPrint (
    SourceDesc,
    SourceDescBytes,
    L"Embedded (raw, %lu.%02lu MB)",
    Hdr->RawSize / 1048576ULL,
    ((Hdr->RawSize % 1048576ULL) * 100ULL) / 1048576ULL
    );
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
LoadKernelFromEsp (
  OUT VOID   **KernelBuf,
  OUT UINTN   *KernelSize,
  OUT BOOLEAN *NeedFree,
  OUT CHAR16  *SourceDesc,
  IN  UINTN    SourceDescBytes
  )
{
  STATIC CONST CHAR16 *CONST Candidates[] = {
    L"\\android\\boot.img",
    L"\\boot\\android_boot.img",
    L"\\android\\Image",
    L"\\android\\Image.efi"
  };
  EFI_STATUS  Status;
  EFI_HANDLE *Handles     = NULL;
  UINTN       HandleCount = 0;
  UINTN       Idx;
  UINTN       PathIdx;

  *KernelBuf  = NULL;
  *KernelSize = 0;
  *NeedFree   = FALSE;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (HandleCount == 0)) {
    return EFI_NOT_FOUND;
  }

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

    for (PathIdx = 0; PathIdx < ARRAY_SIZE (Candidates); PathIdx++) {
      EFI_FILE_PROTOCOL *File     = NULL;
      EFI_FILE_INFO     *Info     = NULL;
      UINTN              FileSize = 0;
      VOID              *Raw      = NULL;

      Status = Root->Open (Root, &File, (CHAR16 *)Candidates[PathIdx], EFI_FILE_MODE_READ, 0);
      if (EFI_ERROR (Status) || (File == NULL)) {
        continue;
      }

      Info = FileHandleGetInfo (File);
      if (Info == NULL) {
        File->Close (File);
        continue;
      }
      FileSize = (UINTN)Info->FileSize;
      FreePool (Info);

      if ((FileSize < ANDROID_MIN_KERNEL_SIZE) || (FileSize > ANDROID_MAX_KERNEL_SIZE + ANDROID_BOOT_PAGE_SIZE)) {
        File->Close (File);
        continue;
      }

      Raw = AllocatePool (FileSize);
      if (Raw == NULL) {
        File->Close (File);
        continue;
      }

      Status = File->Read (File, &FileSize, Raw);
      File->Close (File);
      if (EFI_ERROR (Status)) {
        FreePool (Raw);
        continue;
      }

      if ((FileSize > ANDROID_BOOT_PAGE_SIZE + sizeof (ARM64_IMAGE_HDR)) &&
          (CompareMem (Raw, "ANDROID!", 8) == 0))
      {
        ANDROID_BOOT_HDR_V34 *Hdr = (ANDROID_BOOT_HDR_V34 *)Raw;
        UINT64                TxtOff, ImgSz;

        if (((Hdr->HeaderVersion == 3) || (Hdr->HeaderVersion == 4)) &&
            (Hdr->KernelSize >= ANDROID_MIN_KERNEL_SIZE) &&
            (ANDROID_BOOT_PAGE_SIZE + (UINTN)Hdr->KernelSize <= FileSize) &&
            IsValidArm64Kernel ((UINT8 *)Raw + ANDROID_BOOT_PAGE_SIZE, Hdr->KernelSize, &TxtOff, &ImgSz))
        {
          CopyMem (Raw, (UINT8 *)Raw + ANDROID_BOOT_PAGE_SIZE, Hdr->KernelSize);
          *KernelBuf  = Raw;
          *KernelSize = Hdr->KernelSize;
          *NeedFree   = TRUE;
          UnicodeSPrint (SourceDesc, SourceDescBytes, L"FS[%u]:%s (boot v%u)", (UINTN)Idx, Candidates[PathIdx], Hdr->HeaderVersion);
          Root->Close (Root);
          FreePool (Handles);
          return EFI_SUCCESS;
        }
      } else {
        UINT64 TxtOff, ImgSz;
        if (IsValidArm64Kernel (Raw, FileSize, &TxtOff, &ImgSz)) {
          *KernelBuf  = Raw;
          *KernelSize = FileSize;
          *NeedFree   = TRUE;
          UnicodeSPrint (SourceDesc, SourceDescBytes, L"FS[%u]:%s (raw Image)", (UINTN)Idx, Candidates[PathIdx]);
          Root->Close (Root);
          FreePool (Handles);
          return EFI_SUCCESS;
        }
      }

      FreePool (Raw);
    }

    Root->Close (Root);
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
BOOLEAN
GetHandleGptName (
  IN  EFI_HANDLE  Handle,
  OUT CHAR16     *NameBuf,
  IN  UINTN       NameChars
  )
{
  EFI_STATUS                   Status;
  EFI_PARTITION_INFO_PROTOCOL *PartInfo = NULL;
  EFI_PARTITION_ENTRY         *PartRec  = NULL;

  NameBuf[0] = L'\0';

  Status = gBS->HandleProtocol (Handle, &gEfiPartitionInfoProtocolGuid, (VOID **)&PartInfo);
  if (!EFI_ERROR (Status) && (PartInfo != NULL) && (PartInfo->Type == PARTITION_TYPE_GPT)) {
    StrnCpyS (NameBuf, NameChars, PartInfo->Info.Gpt.PartitionName, 36);
    return TRUE;
  }

  Status = gBS->HandleProtocol (Handle, &gEfiPartitionRecordGuid, (VOID **)&PartRec);
  if (!EFI_ERROR (Status) && (PartRec != NULL)) {
    StrnCpyS (NameBuf, NameChars, PartRec->PartitionName, 36);
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
LoadKernelFromBootPartition (
  IN  CONST CHAR16  *PartName,
  OUT VOID         **KernelBuf,
  OUT UINTN         *KernelSize,
  OUT BOOLEAN       *NeedFree,
  OUT CHAR16        *SourceDesc,
  IN  UINTN          SourceDescBytes
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE *Handles     = NULL;
  UINTN       HandleCount = 0;
  UINTN       Idx;

  *KernelBuf  = NULL;
  *KernelSize = 0;
  *NeedFree   = FALSE;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status) || (HandleCount == 0)) {
    return EFI_NOT_FOUND;
  }

  for (Idx = 0; Idx < HandleCount; Idx++) {
    CHAR16                 GptName[40];
    EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
    UINT32                 BlkSz;
    UINT64                 PartBytes;
    UINT8                 *HdrBuf = NULL;
    UINTN                  HdrReadBytes;
    ANDROID_BOOT_HDR_V34  *Hdr;
    UINT32                 KSize;
    UINT32                 HVer;
    UINTN                  ReadBytes;
    VOID                  *KRaw = NULL;
    UINT64                 TxtOff, ImgSz;

    if (!GetHandleGptName (Handles[Idx], GptName, ARRAY_SIZE (GptName))) {
      continue;
    }
    if (StrCmp (GptName, PartName) != 0) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo);
    if (EFI_ERROR (Status) || (BlkIo == NULL) || (BlkIo->Media == NULL) || !BlkIo->Media->MediaPresent) {
      continue;
    }

    BlkSz     = BlkIo->Media->BlockSize;
    PartBytes = ((UINT64)BlkIo->Media->LastBlock + 1ULL) * (UINT64)BlkSz;
    if ((BlkSz == 0) || (PartBytes < ANDROID_MIN_KERNEL_SIZE)) {
      continue;
    }

    HdrReadBytes = (BlkSz >= ANDROID_BOOT_PAGE_SIZE) ? BlkSz : ANDROID_BOOT_PAGE_SIZE;
    HdrBuf       = AllocateZeroPool (HdrReadBytes);
    if (HdrBuf == NULL) {
      continue;
    }

    Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, HdrReadBytes, HdrBuf);
    if (EFI_ERROR (Status)) {
      FreePool (HdrBuf);
      continue;
    }

    if (CompareMem (HdrBuf, "ANDROID!", 8) != 0) {
      FreePool (HdrBuf);
      continue;
    }

    Hdr   = (ANDROID_BOOT_HDR_V34 *)HdrBuf;
    KSize = Hdr->KernelSize;
    HVer  = Hdr->HeaderVersion;
    FreePool (HdrBuf);

    if (((HVer != 3) && (HVer != 4)) ||
        (KSize < ANDROID_MIN_KERNEL_SIZE) ||
        (KSize > ANDROID_MAX_KERNEL_SIZE) ||
        ((UINT64)ANDROID_BOOT_PAGE_SIZE + KSize > PartBytes))
    {
      continue;
    }

    ReadBytes = ((UINTN)ANDROID_BOOT_PAGE_SIZE + (UINTN)KSize + BlkSz - 1) & ~((UINTN)BlkSz - 1);
    KRaw      = AllocatePool (ReadBytes);
    if (KRaw == NULL) {
      continue;
    }

    Print (L"  [*] Reading UFS %s (%u.%02u MB)...\n",
           PartName, KSize / 1048576U, ((KSize % 1048576U) * 100U) / 1048576U);
    Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, ReadBytes, KRaw);
    if (EFI_ERROR (Status)) {
      FreePool (KRaw);
      continue;
    }

    if (!IsValidArm64Kernel ((UINT8 *)KRaw + ANDROID_BOOT_PAGE_SIZE, KSize, &TxtOff, &ImgSz)) {
      FreePool (KRaw);
      continue;
    }

    CopyMem (KRaw, (UINT8 *)KRaw + ANDROID_BOOT_PAGE_SIZE, KSize);
    *KernelBuf  = KRaw;
    *KernelSize = KSize;
    *NeedFree   = TRUE;
    UnicodeSPrint (SourceDesc, SourceDescBytes, L"UFS:%s (boot v%u, RO)", PartName, HVer);
    FreePool (Handles);
    return EFI_SUCCESS;
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
ExitBootServicesCleanly (
  IN EFI_HANDLE ImageHandle
  )
{
  EFI_STATUS             Status;
  UINTN                  MapSize = 0;
  EFI_MEMORY_DESCRIPTOR *Map     = NULL;
  UINTN                  MapKey  = 0;
  UINTN                  DescSz  = 0;
  UINT32                 DescVer = 0;
  UINTN                  Retry;

  for (Retry = 0; Retry < 5; Retry++) {
    MapSize = 0;
    Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &DescSz, &DescVer);
    if (Status != EFI_BUFFER_TOO_SMALL) {
      return Status;
    }

    MapSize += 4 * DescSz;
    if (Map != NULL) {
      FreePool (Map);
    }
    Map = AllocatePool (MapSize);
    if (Map == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Status = gBS->GetMemoryMap (&MapSize, Map, &MapKey, &DescSz, &DescVer);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = gBS->ExitBootServices (ImageHandle, MapKey);
    if (!EFI_ERROR (Status)) {
      return EFI_SUCCESS;
    }
  }

  if (Map != NULL) {
    FreePool (Map);
  }
  return Status;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  PISTA_ABL_HANDOFF *Handoff     = (PISTA_ABL_HANDOFF *)(UINTN)PISTA_ABL_HANDOFF_ADDR;
  VOID              *Fdt         = NULL;
  UINT64             FdtAddr     = 0;
  UINT64             FdtSize     = 0;
  INT32              ChosenOff   = -1;
  UINT64             InitrdStart = 0;
  UINT64             InitrdEnd   = 0;
  CONST CHAR8       *BootArgs    = NULL;
  INT32              ArgsLen     = 0;
  BOOLEAN            ActiveIsB   = FALSE;
  VOID              *KernelBuf   = NULL;
  UINTN              KernelSize  = 0;
  BOOLEAN            NeedFree    = FALSE;
  CHAR16             SourceDesc[128];
  UINT64             TextOffset  = 0;
  UINT64             ImageSize   = 0;
  UINT64             KernelBase  = PISTA_KERNEL_REGION_BASE;
  UINT64             KernelEntry = 0;
  EFI_STATUS         Status;

  Print (L"\n=== Pista Android Boot (No Slot Switch) ===\n");

  // 1) Validate BootShim handoff FDT from ABL
  if ((Handoff->Magic != PISTA_ABL_HANDOFF_MAGIC) ||
      (Handoff->SavedFdtAddr == 0) ||
      (Handoff->SavedFdtSize < 0x40))
  {
    Print (L"[!] Missing ABL FDT handoff (Magic=0x%016lx Orig=0x%lx)\n",
           Handoff->Magic, Handoff->OrigFdtAddr);
    gBS->Stall (4000000);
    return EFI_NOT_FOUND;
  }

  FdtAddr = Handoff->SavedFdtAddr;
  FdtSize = Handoff->SavedFdtSize;
  Fdt     = (VOID *)(UINTN)FdtAddr;

  if (FdtCheckHeader (Fdt) < 0) {
    Print (L"[!] Invalid FDT header @0x%lx\n", FdtAddr);
    gBS->Stall (4000000);
    return EFI_LOAD_ERROR;
  }

  Print (L"[+] OrigShim: payload=0x%lx  EmbKrn=0x%lx (%lu B)\n",
         Handoff->OrigPayloadAddr, Handoff->EmbKrnAddr, Handoff->EmbKrnTotal);
  Print (L"[+] ABL FDT : orig=0x%lx  saved=0x%lx (%lu B)\n",
         Handoff->OrigFdtAddr, FdtAddr, FdtSize);

  ChosenOff = FdtPathOffset (Fdt, "/chosen");
  if (ChosenOff >= 0) {
    InitrdStart = ReadFdtUintProp (Fdt, ChosenOff, "linux,initrd-start");
    InitrdEnd   = ReadFdtUintProp (Fdt, ChosenOff, "linux,initrd-end");
    BootArgs    = (CONST CHAR8 *)FdtGetProp (Fdt, ChosenOff, "bootargs", &ArgsLen);
  }

  Print (L"[+] Initrd  : 0x%lx - 0x%lx (%lu B)\n",
         InitrdStart, InitrdEnd,
         (InitrdEnd > InitrdStart) ? (InitrdEnd - InitrdStart) : 0ULL);

  if ((InitrdStart >= 0xA8000000ULL && InitrdEnd <= 0xB8000000ULL) ||
      (InitrdStart >= 0xBE360000ULL && InitrdEnd <= 0xD8000000ULL))
  {
    CONST UINT8 *Rb = (CONST UINT8 *)(UINTN)InitrdStart;
    Print (L"[+] InitrdHdr: %02x %02x %02x %02x (expect 02 21 4c 18)\n",
           Rb[0], Rb[1], Rb[2], Rb[3]);
    if (RangesOverlap (InitrdStart, InitrdEnd, 0xBE360000ULL, 0xD8000000ULL)) {
      Print (L"[!] WARN: Initrd overlaps DXE_Heap!\n");
    }
    if (Handoff->EmbKrnAddr != 0 &&
        RangesOverlap (InitrdStart, InitrdEnd, Handoff->EmbKrnAddr, Handoff->EmbKrnAddr + Handoff->EmbKrnTotal))
    {
      Print (L"[!] WARN: Initrd overlaps EmbKrn!\n");
    }
  }

  if ((BootArgs != NULL) && (ArgsLen > 0)) {
    if (AsciiStrStr (BootArgs, "androidboot.slot_suffix=_b") != NULL) {
      ActiveIsB = TRUE;
    }
    Print (L"[+] Slot    : %a (kept unchanged)\n", ActiveIsB ? "_b" : "_a");
  }

  // 2) Locate Android kernel:
  //    Priority 1: ESP (\android\boot.img, \boot\android_boot.img, \android\Image)
  //    Priority 2: Embedded raw kernel inside Mu-pista-android.img
  //    Priority 3: UFS GPT boot_<active> -> boot_<other> (read-only fallback)
  SourceDesc[0] = L'\0';
  Status = LoadKernelFromEsp (&KernelBuf, &KernelSize, &NeedFree, SourceDesc, sizeof (SourceDesc));

  if (EFI_ERROR (Status)) {
    Status = LoadKernelFromEmbedded (Handoff, &KernelBuf, &KernelSize, &NeedFree, SourceDesc, sizeof (SourceDesc));
  }

  if (EFI_ERROR (Status)) {
    CONST CHAR16 *FirstPart  = ActiveIsB ? L"boot_b" : L"boot_a";
    CONST CHAR16 *SecondPart = ActiveIsB ? L"boot_a" : L"boot_b";

    Status = LoadKernelFromBootPartition (FirstPart, &KernelBuf, &KernelSize, &NeedFree, SourceDesc, sizeof (SourceDesc));
    if (EFI_ERROR (Status)) {
      Status = LoadKernelFromBootPartition (SecondPart, &KernelBuf, &KernelSize, &NeedFree, SourceDesc, sizeof (SourceDesc));
    }
  }

  if (EFI_ERROR (Status) || (KernelBuf == NULL)) {
    Print (L"\n[!] Android kernel not found!\n");
    gBS->Stall (5000000);
    return EFI_NOT_FOUND;
  }

  if (!IsValidArm64Kernel (KernelBuf, KernelSize, &TextOffset, &ImageSize)) {
    Print (L"[!] Invalid ARM64 Image header\n");
    if (NeedFree) {
      FreePool (KernelBuf);
    }
    gBS->Stall (4000000);
    return EFI_LOAD_ERROR;
  }

  Print (L"[+] Source  : %s\n", SourceDesc);
  Print (L"[+] Kernel  : file=%u B image_size=0x%lx text_off=0x%lx\n",
         (UINT32)KernelSize, ImageSize, TextOffset);

  // 3) Pick a 2 MB-aligned load address in Kernel Reserv region avoiding BOTH initrd and FDT
  KernelBase = PISTA_KERNEL_REGION_BASE;
  while (KernelBase + TextOffset + ImageSize <= PISTA_KERNEL_REGION_END) {
    if (!RangesOverlap (KernelBase, KernelBase + TextOffset + ImageSize, InitrdStart, InitrdEnd) &&
        !RangesOverlap (KernelBase, KernelBase + TextOffset + ImageSize, FdtAddr, FdtAddr + FdtSize))
    {
      break;
    }
    KernelBase += 0x00200000ULL;
  }

  if (KernelBase + TextOffset + ImageSize > PISTA_KERNEL_REGION_END) {
    Print (L"[!] Not enough space in Kernel region (need 0x%lx)\n", TextOffset + ImageSize);
    if (NeedFree) {
      FreePool (KernelBuf);
    }
    gBS->Stall (4000000);
    return EFI_OUT_OF_RESOURCES;
  }

  KernelEntry = KernelBase + TextOffset;
  Print (L"[+] Booting : Entry=0x%lx..0x%lx FDT=0x%lx\n",
         KernelEntry, KernelEntry + ImageSize, FdtAddr);
  gBS->Stall (300000);

  // CopyMem handles overlapping buffers safely (e.g. EmbKrn @ 0xA8000000 + 32 -> 0xA8000000)
  CopyMem ((VOID *)(UINTN)KernelEntry, KernelBuf, KernelSize);
  if (ImageSize > KernelSize) {
    ZeroMem ((VOID *)(UINTN)(KernelEntry + KernelSize), (UINTN)(ImageSize - KernelSize));
  }
  if (NeedFree) {
    FreePool (KernelBuf);
  }

  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)KernelEntry, (UINTN)ImageSize);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)FdtAddr, (UINTN)FdtSize);

  // 4) ExitBootServices (runs ScmExitBootServicesHandler, stops timers, masks GIC)
  Status = ExitBootServicesCleanly (ImageHandle);
  if (EFI_ERROR (Status)) {
    Print (L"[!] ExitBootServices failed: %r\n", Status);
    gBS->Stall (4000000);
    return Status;
  }

  // 5) Disable IRQs, flush D-cache, turn off MMU/caches, jump to Android kernel
  ArmDisableInterrupts ();
  WriteBackInvalidateDataCache ();
  PistaJumpToLinux (KernelEntry, FdtAddr);

  return EFI_SUCCESS;
}
