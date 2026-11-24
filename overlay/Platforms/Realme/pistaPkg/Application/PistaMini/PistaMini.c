/** PistaMini: big-text diagnostic / chainloader for the pista UEFI port. */
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>
#include <Library/PrintLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/BlockIo.h>
#include <Protocol/LoadedImage.h>
#include <Guid/FileInfo.h>

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL *mGop;
STATIC UINT32                       *mFb;
STATIC UINTN                         mStride;
STATIC UINTN                         mWidth;
STATIC UINTN                         mHeight;
STATIC UINTN                         mCurY;

STATIC
VOID
PutPixel (
  IN UINTN X,
  IN UINTN Y,
  IN UINT32 Color
  )
{
  if ((X < mWidth) && (Y < mHeight)) {
    mFb[Y * mStride + X] = Color;
  }
}

STATIC
VOID
FillRect (
  IN UINTN X,
  IN UINTN Y,
  IN UINTN W,
  IN UINTN H,
  IN UINT32 Color
  )
{
  UINTN i;
  UINTN j;

  for (j = 0; j < H; j++) {
    for (i = 0; i < W; i++) {
      PutPixel (X + i, Y + j, Color);
    }
  }
}

STATIC
VOID
FillScreen (
  IN UINT32 Color
  )
{
  UINTN i;

  for (i = 0; i < mStride * mHeight; i++) {
    mFb[i] = Color;
  }
}

/* 5x7 font, one string per glyph, '1' = pixel. */
typedef struct { CHAR8 C; const CHAR8 *P; } GLYPH;

STATIC CONST GLYPH mGlyphs[] = {
  {'A', "01110" "10001" "10001" "11111" "10001" "10001" "10001"},
  {'B', "11110" "10001" "10001" "11110" "10001" "10001" "11110"},
  {'C', "01111" "10000" "10000" "10000" "10000" "10000" "01111"},
  {'D', "11110" "10001" "10001" "10001" "10001" "10001" "11110"},
  {'E', "11111" "10000" "10000" "11110" "10000" "10000" "11111"},
  {'F', "11111" "10000" "10000" "11110" "10000" "10000" "10000"},
  {'G', "01111" "10000" "10000" "10111" "10001" "10001" "01111"},
  {'H', "10001" "10001" "10001" "11111" "10001" "10001" "10001"},
  {'I', "11111" "00100" "00100" "00100" "00100" "00100" "11111"},
  {'K', "10001" "10010" "10100" "11000" "10100" "10010" "10001"},
  {'L', "10000" "10000" "10000" "10000" "10000" "10000" "11111"},
  {'M', "10001" "11011" "10101" "10101" "10001" "10001" "10001"},
  {'N', "10001" "11001" "10101" "10011" "10001" "10001" "10001"},
  {'O', "01110" "10001" "10001" "10001" "10001" "10001" "01110"},
  {'P', "11110" "10001" "10001" "11110" "10000" "10000" "10000"},
  {'R', "11110" "10001" "10001" "11110" "10100" "10010" "10001"},
  {'S', "01111" "10000" "10000" "01110" "00001" "00001" "11110"},
  {'T', "11111" "00100" "00100" "00100" "00100" "00100" "00100"},
  {'U', "10001" "10001" "10001" "10001" "10001" "10001" "01110"},
  {'V', "10001" "10001" "10001" "10001" "10001" "01010" "00100"},
  {'W', "10001" "10001" "10001" "10101" "10101" "11011" "10001"},
  {'Y', "10001" "10001" "01010" "00100" "00100" "00100" "00100"},
  {'0', "01110" "10011" "10101" "10101" "10101" "11001" "01110"},
  {'1', "00100" "01100" "00100" "00100" "00100" "00100" "01110"},
  {'2', "01110" "10001" "00001" "00010" "00100" "01000" "11111"},
  {'3', "11111" "00010" "00100" "00010" "00001" "10001" "01110"},
  {'4', "00010" "00110" "01010" "10010" "11111" "00010" "00010"},
  {'5', "11111" "10000" "11110" "00001" "00001" "10001" "01110"},
  {'6', "00110" "01000" "10000" "11110" "10001" "10001" "01110"},
  {'7', "11111" "00001" "00010" "00100" "01000" "01000" "01000"},
  {'8', "01110" "10001" "10001" "01110" "10001" "10001" "01110"},
  {'9', "01110" "10001" "10001" "01111" "00001" "00010" "01100"},
  {'.', "00000" "00000" "00000" "00000" "00000" "01100" "01100"},
  {'/', "00001" "00010" "00010" "00100" "01000" "01000" "10000"},
  {':', "00000" "01100" "01100" "00000" "01100" "01100" "00000"},
  {'-', "00000" "00000" "00000" "11111" "00000" "00000" "00000"},
  {' ', "00000" "00000" "00000" "00000" "00000" "00000" "00000"},
};

STATIC
CONST CHAR8 *
GlyphOf (
  IN CHAR16 C
  )
{
  UINTN i;

  for (i = 0; i < sizeof (mGlyphs) / sizeof (mGlyphs[0]); i++) {
    if (mGlyphs[i].C == (CHAR8)C) {
      return mGlyphs[i].P;
    }
  }
  return NULL;
}

STATIC
UINTN
DrawGlyph (
  IN CHAR16 Char,
  IN UINTN  X,
  IN UINTN  Y,
  IN UINTN  Factor
  )
{
  CONST CHAR8 *G = GlyphOf (Char);
  UINTN       Row;
  UINTN       Col;

  if (G == NULL) {
    return 6 * Factor;
  }
  for (Row = 0; Row < 7; Row++) {
    for (Col = 0; Col < 5; Col++) {
      if (G[Row * 5 + Col] == '1') {
        FillRect (X + Col * Factor, Y + Row * Factor, Factor, Factor, 0x00FFFFFF);
      }
    }
  }
  return 6 * Factor;
}

STATIC
VOID
BigText (
  IN CONST CHAR16 *Text,
  IN UINTN        Factor
  )
{
  UINTN X = 140;

  while (*Text != 0) {
    X += DrawGlyph (*Text, X, mCurY, Factor);
    Text++;
  }
  mCurY += 14 * Factor;
}

// Try to boot \EFI\BOOT\BOOTAA64.EFI from every simple filesystem.
STATIC
EFI_STATUS
TryBootFromFs (
  VOID
  )
{
  EFI_HANDLE                  *Handles = NULL;
  UINTN                       Count = 0;
  UINTN                       Index;
  EFI_STATUS                  Status;
  CHAR16                      *Path = L"\\EFI\\BOOT\\BOOTAA64.EFI";
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL           *Root;
  EFI_FILE_PROTOCOL           *File;
  EFI_DEVICE_PATH_PROTOCOL    *FilePath;
  EFI_HANDLE                  ImageHandle;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                    NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    BigText (L"NO FILE SYSTEM", 3);
    return Status;
  }

  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiSimpleFileSystemProtocolGuid,
                                        (VOID **)&Fs))) {
      continue;
    }
    if (EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }
    Status = Root->Open (Root, &File, Path, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status)) {
      BigText (L"FOUND BOOTAA64.EFI", 3);
      FilePath = FileDevicePath (Handles[Index], Path);
      Status = gBS->LoadImage (FALSE, gImageHandle, FilePath, NULL, 0, &ImageHandle);
      if (!EFI_ERROR (Status)) {
        BigText (L"STARTING...", 3);
        gBS->StartImage (ImageHandle, NULL, NULL);
      } else {
        BigText (L"LOAD FAILED", 3);
      }
      File->Close (File);
      Root->Close (Root);
      return Status;
    }
    Root->Close (Root);
  }

  BigText (L"NO ESP FOUND", 3);
  return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mGop);
  if (!EFI_ERROR (Status)) {
    mFb     = (UINT32 *)(UINTN)mGop->Mode->FrameBufferBase;
    mStride = mGop->Mode->Info->PixelsPerScanLine;
    mWidth  = mGop->Mode->Info->HorizontalResolution;
    mHeight = mGop->Mode->Info->VerticalResolution;
  } else {
    mGop = NULL;
  }

  if (mFb == NULL) {
    Print (L"PISTA: no GOP\n");
    for (;;) {
      gBS->Stall (1000000);
    }
  }

  FillScreen (0x00000000);
  mCurY = 320;
  BigText (L"PISTA UEFI", 4);
  BigText (L"APP RUNNING", 3);
  Status = TryBootFromFs ();
  if (EFI_ERROR (Status)) {
    BigText (L"MAP -R EQUIVALENT:", 1);
  }
  {
    EFI_HANDLE *Bh = NULL; UINTN Bn = 0;

    BigText (L"A", 5);
    if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Bn, &Bh))) {
      BigText (L"B", 5);
      if (Bn == 0) {
        BigText (L"BLK 0", 4);
      } else {
        BigText (L"BLK OK", 4);
      }
    } else {
      BigText (L"C", 5);
    }
  }

  {
    EFI_EVENT Ev = NULL;
    UINTN     Idx = 0;
    BigText (L"T1", 5);
    if (!EFI_ERROR (gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Ev))) {
      gBS->SetTimer (Ev, TimerRelative, 20000000ULL);
      gBS->WaitForEvent (1, &Ev, &Idx);
      BigText (L"T2", 5);
      gBS->CloseEvent (Ev);
    } else {
      BigText (L"T0", 5);
    }
  }

  for (;;) {
    gBS->Stall (1000000);
  }

  return EFI_SUCCESS;
}
