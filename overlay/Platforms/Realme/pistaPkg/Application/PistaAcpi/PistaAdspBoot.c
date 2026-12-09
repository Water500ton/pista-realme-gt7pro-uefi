/** @file
  ADSP PAS (Peripheral Authentication Service) bring-up via direct ARM64 SMC
  for the Windows (ACPI) boot path on realme GT7 Pro (pista / SM8750).

  Copyright (c) 2026, pista UEFI contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <PiDxe.h>
#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Library/ArmSmcLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/Cpu.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>

#include "PistaAdspBoot.h"

//
// TrustZone SMC IDs (SMCCC 64-bit SiP Standard Calls, matching Linux qcom_scm).
//
#define TZ_PIL_INIT_ID                  0x42000201ULL
#define TZ_PIL_MEM_ID                   0x42000202ULL
#define TZ_PIL_AUTH_RESET_ID            0x42000205ULL
#define TZ_PIL_UNLOCK_XPU_ID            0x42000206ULL
#define TZ_PIL_IS_SUBSYS_SUPPORTED_ID   0x42000207ULL

#define QCOM_SCM_MP_SHM_BRIDGE_CREATE   0x42000C1EULL
#define QCOM_SCM_MP_SHM_BRIDGE_DELETE   0x42000C1FULL

#define QCOM_SCM_INTERRUPTED            1LL
#define QCOM_SCM_WAITQ_SLEEP            2LL

//
// ParamId encoding: nargs in [3:0], arg types in 2-bit fields starting at bit 4.
//   VAL = 0, RO = 1, RW = 2, BUFVAL = 3
//
#define PARAM_ID_1(t0)                  (1U | ((t0) << 4))
#define PARAM_ID_2(t0, t1)              (2U | ((t0) << 4) | ((t1) << 6))
#define PARAM_ID_3(t0, t1, t2)          (3U | ((t0) << 4) | ((t1) << 6) | ((t2) << 8))
#define PARAM_ID_4(t0, t1, t2, t3)      (4U | ((t0) << 4) | ((t1) << 6) | ((t2) << 8) | ((t3) << 10))

#define QCOM_SCM_VAL                    0U
#define QCOM_SCM_RW                     2U

#define PAS_ID_ADSP                     0x01U
#define PAS_ID_ADSP_DTB                 0x24U

#define ADSP_DTB_MEM_BASE               0x9ED80000ULL
#define ADSP_DTB_MEM_SIZE               0x00080000ULL
#define ADSP_MEM_BASE                   0x9EE00000ULL
#define ADSP_MEM_SIZE                   0x05080000ULL

//
// Qualcomm EFI_NPA_PROTOCOL (no This pointer on methods).
//
#define PISTA_NPA_PROTOCOL_GUID \
  { 0x79D6C870, 0x725E, 0x489E, { 0xA0, 0xA1, 0x27, 0xE7, 0xA5, 0xD0, 0xCB, 0x35 } }

typedef VOID *(EFIAPI *PISTA_NPA_CREATE_SYNC_CLIENT_EX)(
  IN CONST CHAR8  *ResourceName,
  IN CONST CHAR8  *ClientName,
  IN UINT32       ClientType,
  IN UINT32       ClientValue,
  IN VOID         *ClientRef
  );

typedef VOID (EFIAPI *PISTA_NPA_ISSUE_VECTOR_REQUEST)(
  IN VOID    *Client,
  IN UINT32  NumElems,
  IN UINT32  *Vector
  );

typedef struct {
  UINT64                            Revision;
  VOID                              *Init;
  PISTA_NPA_CREATE_SYNC_CLIENT_EX   CreateSyncClientEx;
  VOID                              *Pad[15];
  PISTA_NPA_ISSUE_VECTOR_REQUEST    IssueVectorRequest;
} PISTA_NPA_PROTOCOL;

typedef struct {
  UINT32  MasterId;
  UINT32  SlaveId;
} ICB_MASTER_SLAVE;

typedef struct {
  UINT64  Ab;
  UINT64  Ib;
} ICB_BW_REQUEST;

//
// Minimal ELF32 headers for Qualcomm .mdt / .bXX split firmware images.
//
#pragma pack(1)
typedef struct {
  UINT8   e_ident[16];
  UINT16  e_type;
  UINT16  e_machine;
  UINT32  e_version;
  UINT32  e_entry;
  UINT32  e_phoff;
  UINT32  e_shoff;
  UINT32  e_flags;
  UINT16  e_ehsize;
  UINT16  e_phentsize;
  UINT16  e_phnum;
  UINT16  e_shentsize;
  UINT16  e_shnum;
  UINT16  e_shstrndx;
} ELF32_EHDR;

typedef struct {
  UINT32  p_type;
  UINT32  p_offset;
  UINT32  p_vaddr;
  UINT32  p_paddr;
  UINT32  p_filesz;
  UINT32  p_memsz;
  UINT32  p_flags;
  UINT32  p_align;
} ELF32_PHDR;
#pragma pack()

#define PT_LOAD                         1U
#define PF_QCOM_HASH_MASK               (0x7U << 24)
#define PF_QCOM_HASH_VAL                (0x2U << 24)

STATIC BOOLEAN   mAdspStarted = FALSE;

STATIC
UINT64
ReadSysRegCurrentEl (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, CurrentEL" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegDaif (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, DAIF" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegIsr (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, ISR_EL1" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegIccPmr (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, S3_0_C4_C6_0" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegIccIgrpen1 (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, S3_0_C12_C12_7" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegIccRpr (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, S3_0_C12_C11_3" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegIccHppir1 (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, S3_0_C12_C12_2" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegCntpCtl (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, CNTP_CTL_EL0" : "=r"(Val));
  return Val;
}

STATIC
UINT64
ReadSysRegCntvCtl (
  VOID
  )
{
  UINT64  Val;
  __asm__ volatile ("mrs %0, CNTV_CTL_EL0" : "=r"(Val));
  return Val;
}

STATIC
VOID
WriteSysRegCntvCtl (
  IN UINT64  Val
  )
{
  __asm__ volatile ("msr CNTV_CTL_EL0, %0\nisb" :: "r"(Val));
}

STATIC
VOID
PrintCpuIrqState (
  IN CONST CHAR16  *Tag
  )
{
  UINT32  GicdCtlr;
  UINT32  R_En;
  UINT32  R_Pend;
  UINT32  R_Act;
  UINT32  Word;
  UINT32  En;
  UINT32  Pend;
  UINT32  Act;

  Print (
    L"PistaAdsp: %s EL=%u DAIF=0x%x ISR=0x%x PMR=0x%x GRP1=%u RPR=0x%x HPPIR1=%u CNTP=0x%x CNTV=0x%x\n",
    Tag,
    (UINT32)((ReadSysRegCurrentEl () >> 2) & 0x3U),
    (UINT32)ReadSysRegDaif (),
    (UINT32)ReadSysRegIsr (),
    (UINT32)ReadSysRegIccPmr (),
    (UINT32)ReadSysRegIccIgrpen1 (),
    (UINT32)ReadSysRegIccRpr (),
    (UINT32)ReadSysRegIccHppir1 (),
    (UINT32)ReadSysRegCntpCtl (),
    (UINT32)ReadSysRegCntvCtl ()
    );

  GicdCtlr = MmioRead32 (0x16000000ULL);
  R_En     = MmioRead32 (0x16090100ULL);
  R_Pend   = MmioRead32 (0x16090200ULL);
  R_Act    = MmioRead32 (0x16090300ULL);
  Print (L"PistaAdsp: %s GICD_CTLR=0x%x GICR0 en=0x%x pend=0x%x act=0x%x\n", Tag, GicdCtlr, R_En, R_Pend, R_Act);

  for (Word = 1; Word < 32; Word++) {
    En   = MmioRead32 (0x16000100ULL + (UINT64)Word * 4ULL);
    Pend = MmioRead32 (0x16000200ULL + (UINT64)Word * 4ULL);
    Act  = MmioRead32 (0x16000300ULL + (UINT64)Word * 4ULL);
    if ((En != 0) || (Pend != 0) || (Act != 0)) {
      Print (L"PistaAdsp:   GICD[%u] en=0x%x pend=0x%x act=0x%x\n", Word, En, Pend, Act);
    }
  }
}

/**
  Invoke an ARM64 Qualcomm SCM SMC using the exact Linux __scm_smc_do_quirk
  resume convention:
    - Call 0: a0 = FuncId, a1..a5 = args, a6 = 0
    - On res.a0 == QCOM_SCM_INTERRUPTED (1):
        a0 = 1, a1..a5 = ORIGINAL args, a6 = res.a6
  Capped at MaxRetries so it can never hang the board.
**/
STATIC
INT64
PistaSmcCall (
  IN  UINT64   FuncId,
  IN  UINT64   Arg1,
  IN  UINT64   Arg2,
  IN  UINT64   Arg3,
  IN  UINT64   Arg4,
  IN  UINT64   Arg5,
  IN  UINT32   MaxRetries,
  IN  BOOLEAN  Verbose,
  OUT UINT64   *OutR1 OPTIONAL,
  OUT UINT64   *OutR2 OPTIONAL,
  OUT UINT64   *OutR3 OPTIONAL,
  OUT UINT32   *OutRetries OPTIONAL
  )
{
  ARM_SMC_ARGS  Args;
  UINT64        A0;
  UINT64        SessionA6;
  UINT32        Iter;

  A0        = FuncId;
  SessionA6 = 0;

  for (Iter = 0; Iter <= MaxRetries; Iter++) {
    ZeroMem (&Args, sizeof (Args));
    Args.Arg0 = A0;
    Args.Arg1 = Arg1;
    Args.Arg2 = Arg2;
    Args.Arg3 = Arg3;
    Args.Arg4 = Arg4;
    Args.Arg5 = Arg5;
    Args.Arg6 = SessionA6;

    ArmCallSmc (&Args);

    if (Verbose && (Iter < 3)) {
      Print (
        L"PistaAdsp:   smc[%u] in_a0=0x%lx -> r0=0x%lx r1=0x%lx r2=0x%lx r3=0x%lx r6=0x%lx isr=0x%x\n",
        Iter,
        A0,
        Args.Arg0,
        Args.Arg1,
        Args.Arg2,
        Args.Arg3,
        Args.Arg6,
        (UINT32)ReadSysRegIsr ()
        );
    }

    if ((INT64)Args.Arg0 == QCOM_SCM_INTERRUPTED) {
      A0        = (UINT64)QCOM_SCM_INTERRUPTED;
      SessionA6 = Args.Arg6;
      continue;
    }

    break;
  }

  if (Verbose && (Iter >= 3)) {
    Print (
      L"PistaAdsp:   smc[%u] last -> r0=0x%lx r1=0x%lx r2=0x%lx r6=0x%lx\n",
      Iter,
      Args.Arg0,
      Args.Arg1,
      Args.Arg2,
      Args.Arg6
      );
  }

  if (OutR1 != NULL) {
    *OutR1 = Args.Arg1;
  }
  if (OutR2 != NULL) {
    *OutR2 = Args.Arg2;
  }
  if (OutR3 != NULL) {
    *OutR3 = Args.Arg3;
  }
  if (OutRetries != NULL) {
    *OutRetries = Iter;
  }

  return (INT64)Args.Arg0;
}

STATIC
EFI_STATUS
ReadFileToBuffer (
  IN  EFI_FILE_PROTOCOL  *Root,
  IN  CONST CHAR16       *Path,
  OUT VOID               **BufOut,
  OUT UINTN              *SizeOut
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *File;
  EFI_FILE_INFO      *Info;
  UINTN              InfoSize;
  VOID               *Buf;
  UINTN              ReadSize;

  *BufOut  = NULL;
  *SizeOut = 0;

  Status = Root->Open (Root, &File, (CHAR16 *)Path, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  InfoSize = sizeof (EFI_FILE_INFO) + 256;
  Info     = AllocateZeroPool (InfoSize);
  if (Info == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
  if (EFI_ERROR (Status)) {
    FreePool (Info);
    File->Close (File);
    return Status;
  }

  ReadSize = (UINTN)Info->FileSize;
  FreePool (Info);

  // Page-aligned allocation for SHM bridge / TZ DMA.
  Buf = AllocatePages (EFI_SIZE_TO_PAGES (ReadSize));
  if (Buf == NULL) {
    File->Close (File);
    return EFI_OUT_OF_RESOURCES;
  }

  ZeroMem (Buf, EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (ReadSize)));
  Status = File->Read (File, &ReadSize, Buf);
  File->Close (File);
  if (EFI_ERROR (Status)) {
    FreePages (Buf, EFI_SIZE_TO_PAGES (ReadSize));
    return Status;
  }

  WriteBackDataCacheRange (Buf, EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (ReadSize)));
  *BufOut  = Buf;
  *SizeOut = ReadSize;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
FindModemRoot (
  OUT EFI_FILE_PROTOCOL  **RootOut
  )
{
  EFI_STATUS                       Status;
  EFI_HANDLE                       *Handles;
  UINTN                            Count;
  UINTN                            Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *TestFile;

  *RootOut = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || (Fs == NULL)) {
      continue;
    }
    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || (Root == NULL)) {
      continue;
    }
    Status = Root->Open (Root, &TestFile, L"\\image\\adsp.mdt", EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status)) {
      TestFile->Close (TestFile);
      Print (L"PistaAdsp: found modem volume (fs %u/%u)\n", (UINT32)(Index + 1), (UINT32)Count);
      FreePool (Handles);
      *RootOut = Root;
      return EFI_SUCCESS;
    }
    Root->Close (Root);
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
BootPasImage (
  IN EFI_FILE_PROTOCOL  *ModemRoot,
  IN CONST CHAR16       *Name,
  IN UINT32             PasId,
  IN UINT64             TargetBase,
  IN UINT64             TargetMaxSize
  )
{
  EFI_STATUS  Status;
  CHAR16      Path[64];
  VOID        *MdtBuf;
  UINTN       MdtSize;
  UINTN       MdtAllocSize;
  ELF32_EHDR  *Ehdr;
  ELF32_PHDR  *Phdrs;
  UINT32      Index;
  UINT64      MinAddr;
  UINT64      MaxAddr;
  UINT64      Span;
  INT64       Rc;
  UINT64                 R1;
  UINT64                 R2;
  UINT64                 R3;
  UINT32                 Retries;
  EFI_CPU_ARCH_PROTOCOL  *CpuArch;
  BOOLEAN                MarkedUc;

  UnicodeSPrint (Path, sizeof (Path), L"\\image\\%s.mdt", Name);
  Status = ReadFileToBuffer (ModemRoot, Path, &MdtBuf, &MdtSize);
  if (EFI_ERROR (Status)) {
    Print (L"PistaAdsp: [%s] read %s failed: %r\n", Name, Path, Status);
    return Status;
  }

  MdtAllocSize = EFI_PAGES_TO_SIZE (EFI_SIZE_TO_PAGES (MdtSize));
  Ehdr         = (ELF32_EHDR *)MdtBuf;
  Phdrs        = (ELF32_PHDR *)((UINT8 *)MdtBuf + Ehdr->e_phoff);

  MinAddr = ~0ULL;
  MaxAddr = 0;
  for (Index = 0; Index < Ehdr->e_phnum; Index++) {
    if ((Phdrs[Index].p_type != PT_LOAD) || (Phdrs[Index].p_memsz == 0)) {
      continue;
    }
    if ((Phdrs[Index].p_flags & PF_QCOM_HASH_MASK) == PF_QCOM_HASH_VAL) {
      continue;
    }
    if (Phdrs[Index].p_paddr < MinAddr) {
      MinAddr = Phdrs[Index].p_paddr;
    }
    if ((UINT64)Phdrs[Index].p_paddr + Phdrs[Index].p_memsz > MaxAddr) {
      MaxAddr = (UINT64)Phdrs[Index].p_paddr + Phdrs[Index].p_memsz;
    }
  }

  Span = MaxAddr - MinAddr;
  Print (
    L"PistaAdsp: [%s] pas=0x%x mdt=%u@0x%lx span=0x%lx -> 0x%lx\n",
    Name,
    PasId,
    (UINT32)MdtSize,
    (UINT64)(UINTN)MdtBuf,
    Span,
    TargetBase
    );

  if ((Span == 0) || (Span > TargetMaxSize)) {
    Print (L"PistaAdsp: [%s] span 0x%lx exceeds window 0x%lx\n", Name, Span, TargetMaxSize);
    FreePages (MdtBuf, EFI_SIZE_TO_PAGES (MdtSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  // Per Linux qcom_scm.c: do NOT create an SHM bridge for PIL metadata
  // (hypervisor creates one internally; passing an existing SHM bridge fails),
  // and mark the 4K-aligned MDT buffer non-cacheable (EFI_MEMORY_UC) to avoid
  // XPU violations while TZ protects it.
  CpuArch  = NULL;
  MarkedUc = FALSE;
  WriteBackInvalidateDataCacheRange (MdtBuf, MdtAllocSize);
  Status = gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&CpuArch);
  if (!EFI_ERROR (Status) && (CpuArch != NULL)) {
    Status = CpuArch->SetMemoryAttributes (CpuArch, (EFI_PHYSICAL_ADDRESS)(UINTN)MdtBuf, MdtAllocSize, EFI_MEMORY_UC);
    if (!EFI_ERROR (Status)) {
      MarkedUc = TRUE;
    }
    Print (L"PistaAdsp: [%s] 0/4 MDT SetMemoryAttributes(UC)=%r\n", Name, Status);
  }

  // 1/4 TZ_PIL_INIT_ID (exact Linux __scm_smc_do_quirk loop, with CNTV masked).
  {
    UINT64  SavedCntv = ReadSysRegCntvCtl ();
    WriteSysRegCntvCtl (0);
    Rc = PistaSmcCall (
           TZ_PIL_INIT_ID,
           PARAM_ID_2 (QCOM_SCM_VAL, QCOM_SCM_RW),
           PasId,
           (UINT64)(UINTN)MdtBuf,
           0,
           0,
           5000,
           TRUE,
           &R1,
           &R2,
           &R3,
           &Retries
           );
    WriteSysRegCntvCtl (SavedCntv);
  }
  Print (L"PistaAdsp: [%s] 1/4 PAS_INIT(64) r0=0x%lx r1=0x%lx ret=%u\n", Name, (UINT64)Rc, R1, Retries);

  if (MarkedUc && (CpuArch != NULL)) {
    CpuArch->SetMemoryAttributes (CpuArch, (EFI_PHYSICAL_ADDRESS)(UINTN)MdtBuf, MdtAllocSize, EFI_MEMORY_WB);
  }

  if (Rc != 0) {
    FreePages (MdtBuf, EFI_SIZE_TO_PAGES (MdtSize));
    return EFI_DEVICE_ERROR;
  }

  // 2/4 TZ_PIL_MEM_ID
  Rc = PistaSmcCall (
         TZ_PIL_MEM_ID,
         PARAM_ID_3 (QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL),
         PasId,
         TargetBase,
         Span,
         0,
         200,
         FALSE,
         &R1,
         &R2,
         &R3,
         &Retries
         );
  Print (L"PistaAdsp: [%s] 2/4 PAS_MEM r0=0x%lx ret=%u\n", Name, (UINT64)Rc, Retries);
  if (Rc != 0) {
    FreePages (MdtBuf, EFI_SIZE_TO_PAGES (MdtSize));
    return EFI_DEVICE_ERROR;
  }

  // 3/4 Load all PT_LOAD segments (.bXX) into TargetBase.
  ZeroMem ((VOID *)(UINTN)TargetBase, (UINTN)Span);
  for (Index = 0; Index < Ehdr->e_phnum; Index++) {
    UINT64  DestAddr;
    VOID    *SegBuf;
    UINTN   SegSize;

    if ((Phdrs[Index].p_type != PT_LOAD) || (Phdrs[Index].p_memsz == 0)) {
      continue;
    }
    if ((Phdrs[Index].p_flags & PF_QCOM_HASH_MASK) == PF_QCOM_HASH_VAL) {
      continue;
    }
    if (Phdrs[Index].p_filesz == 0) {
      continue;
    }

    DestAddr = TargetBase + ((UINT64)Phdrs[Index].p_paddr - MinAddr);
    UnicodeSPrint (Path, sizeof (Path), L"\\image\\%s.b%02u", Name, Index);
    Status = ReadFileToBuffer (ModemRoot, Path, &SegBuf, &SegSize);
    if (EFI_ERROR (Status)) {
      Print (L"PistaAdsp: [%s] read %s failed: %r\n", Name, Path, Status);
      FreePages (MdtBuf, EFI_SIZE_TO_PAGES (MdtSize));
      return Status;
    }
    if (SegSize > Phdrs[Index].p_filesz) {
      SegSize = Phdrs[Index].p_filesz;
    }
    CopyMem ((VOID *)(UINTN)DestAddr, SegBuf, SegSize);
    FreePages (SegBuf, EFI_SIZE_TO_PAGES (SegSize));
  }
  WriteBackDataCacheRange ((VOID *)(UINTN)TargetBase, (UINTN)Span);
  Print (L"PistaAdsp: [%s] 3/4 segments loaded\n", Name);

  // 4/4 TZ_PIL_AUTH_RESET_ID
  Rc = PistaSmcCall (
         TZ_PIL_AUTH_RESET_ID,
         PARAM_ID_1 (QCOM_SCM_VAL),
         PasId,
         0,
         0,
         0,
         200,
         TRUE,
         &R1,
         &R2,
         &R3,
         &Retries
         );
  Print (L"PistaAdsp: [%s] 4/4 PAS_AUTH_RESET r0=0x%lx ret=%u\n", Name, (UINT64)Rc, Retries);

  FreePages (MdtBuf, EFI_SIZE_TO_PAGES (MdtSize));
  return (Rc == 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
PistaAdspEnsureStarted (
  VOID
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *ModemRoot;
  INT64              RcDtb;
  INT64              RcAdsp;
  UINT64             SupDtb;
  UINT64             SupAdsp;

  if (mAdspStarted) {
    return EFI_SUCCESS;
  }

  PrintCpuIrqState (L"pre");

  SupDtb  = 0;
  SupAdsp = 0;
  RcDtb = PistaSmcCall (
            TZ_PIL_IS_SUBSYS_SUPPORTED_ID,
            PARAM_ID_1 (QCOM_SCM_VAL),
            PAS_ID_ADSP_DTB,
            0,
            0,
            0,
            10,
            FALSE,
            &SupDtb,
            NULL,
            NULL,
            NULL
            );
  RcAdsp = PistaSmcCall (
             TZ_PIL_IS_SUBSYS_SUPPORTED_ID,
             PARAM_ID_1 (QCOM_SCM_VAL),
             PAS_ID_ADSP,
             0,
             0,
             0,
             10,
             FALSE,
             &SupAdsp,
             NULL,
             NULL,
             NULL
             );
  Print (L"PistaAdsp: PAS supported: dtb=%lu(rc=%ld) adsp=%lu(rc=%ld)\n", SupDtb, RcDtb, SupAdsp, RcAdsp);

  Status = FindModemRoot (&ModemRoot);
  if (EFI_ERROR (Status)) {
    Print (L"PistaAdsp: modem volume not found: %r\n", Status);
    return Status;
  }

  Status = BootPasImage (ModemRoot, L"adsp_dtb", PAS_ID_ADSP_DTB, ADSP_DTB_MEM_BASE, ADSP_DTB_MEM_SIZE);
  if (EFI_ERROR (Status)) {
    PrintCpuIrqState (L"post-dtb");
    ModemRoot->Close (ModemRoot);
    return Status;
  }

  Status = BootPasImage (ModemRoot, L"adsp", PAS_ID_ADSP, ADSP_MEM_BASE, ADSP_MEM_SIZE);
  ModemRoot->Close (ModemRoot);
  if (EFI_ERROR (Status)) {
    PrintCpuIrqState (L"post-adsp");
    return Status;
  }

  mAdspStarted = TRUE;
  Print (L"PistaAdsp: ADSP started!\n");
  return EFI_SUCCESS;
}

VOID
PistaAdspStopOtg (
  VOID
  )
{
  // Nothing to undo here; PistaUsbOtgStop handles GLINK OTG shutdown.
}
