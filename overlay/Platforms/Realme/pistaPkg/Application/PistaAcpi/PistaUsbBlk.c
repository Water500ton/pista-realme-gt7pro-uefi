/** @file
  PistaUsbBlk - UEFI USB-C Virtual Disk BlockIo backed by Linux PC host server
  (tools/pista_usb_disk_server.py) over Qualcomm EFI_USBFN_IO_PROTOCOL.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/UsbFunctionIo.h>

#include "PistaUsbBlk.h"

#define PISTA_USBBLK_VID          0x18D1
#define PISTA_USBBLK_PID          0x9090
#define PISTA_USBBLK_REQ_MAGIC    0x4B4C4250U /* 'PBLK' */
#define PISTA_USBBLK_RSP_MAGIC    0x50535250U /* 'PRSP' */
#define PISTA_USBBLK_OP_INFO      1
#define PISTA_USBBLK_OP_READ      2
#define PISTA_USBBLK_OP_WRITE     3
#define PISTA_USBBLK_OP_FLUSH     4
#define PISTA_USBBLK_SECTOR_SIZE  512U
#define PISTA_USBBLK_MAX_SECTORS  128U        /* 64 KiB */
#define PISTA_USBBLK_MAX_BYTES    (PISTA_USBBLK_SECTOR_SIZE * PISTA_USBBLK_MAX_SECTORS)

#define PISTA_DWC3_BASE           0x0A600000ULL
#define PISTA_DWC3_GSNPSID        0xC120ULL
#define PISTA_DWC3_DCTL           0xC704ULL
#define PISTA_DWC3_DSTS           0xC70CULL
#define PISTA_DWC3_DCTL_RUN_STOP  BIT31

#define PISTA_USB_CONFIG_GUID \
  { 0xE722B03F, 0xB250, 0x42CE, { 0x8E, 0xBD, 0x5B, 0xD5, 0x18, 0x12, 0xD0, 0x37 } }

#define PISTA_USBBLK_VENDOR_DP_GUID \
  { 0x51A8C310, 0x7E4B, 0x4D92, { 0x9A, 0x31, 0x62, 0xF0, 0xB1, 0x88, 0x45, 0x20 } }

#pragma pack(1)
typedef struct {
  UINT32  Magic;
  UINT32  Seq;
  UINT16  Op;
  UINT16  Reserved;
  UINT32  Count;
  UINT64  Lba;
  UINT64  Reserved2;
} PISTA_BLK_REQ;

typedef struct {
  UINT32  Magic;
  UINT32  Seq;
  UINT32  Status;
  UINT32  BlockSize;
  UINT64  TotalBlocks;
  UINT64  Reserved;
} PISTA_BLK_RSP;

typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} PISTA_USBBLK_DEVICE_PATH;
#pragma pack()

STATIC EFI_USB_DEVICE_DESCRIPTOR  mDevDesc = {
  sizeof (EFI_USB_DEVICE_DESCRIPTOR),
  USB_DESC_TYPE_DEVICE,
  0x0200,
  0x00,
  0x00,
  0x00,
  64,
  PISTA_USBBLK_VID,
  PISTA_USBBLK_PID,
  0x0100,
  0,
  0,
  0,
  1
};

STATIC EFI_USB_CONFIG_DESCRIPTOR  mCfgDesc = {
  sizeof (EFI_USB_CONFIG_DESCRIPTOR),
  USB_DESC_TYPE_CONFIG,
  sizeof (EFI_USB_CONFIG_DESCRIPTOR) +
  sizeof (EFI_USB_INTERFACE_DESCRIPTOR) +
  2 * sizeof (EFI_USB_ENDPOINT_DESCRIPTOR),
  1,
  1,
  0,
  0xC0,
  0x00
};

STATIC EFI_USB_INTERFACE_DESCRIPTOR  mIfDesc = {
  sizeof (EFI_USB_INTERFACE_DESCRIPTOR),
  USB_DESC_TYPE_INTERFACE,
  0,
  0,
  2,
  0xFF,
  0x42,
  0x01,
  0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  mEpOutDesc = {
  sizeof (EFI_USB_ENDPOINT_DESCRIPTOR),
  USB_DESC_TYPE_ENDPOINT,
  0x01,
  USB_ENDPOINT_BULK,
  512,
  0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  mEpInDesc = {
  sizeof (EFI_USB_ENDPOINT_DESCRIPTOR),
  USB_DESC_TYPE_ENDPOINT,
  0x81,
  USB_ENDPOINT_BULK,
  512,
  0
};

STATIC EFI_USB_ENDPOINT_DESCRIPTOR  *mEpTable[2] = {
  &mEpOutDesc,
  &mEpInDesc
};

STATIC EFI_USB_INTERFACE_INFO  mIfInfo = {
  &mIfDesc,
  mEpTable
};

STATIC EFI_USB_INTERFACE_INFO  *mIfTable[1] = {
  &mIfInfo
};

STATIC EFI_USB_CONFIG_INFO  mCfgInfo = {
  &mCfgDesc,
  mIfTable
};

STATIC EFI_USB_CONFIG_INFO  *mCfgTable[1] = {
  &mCfgInfo
};

STATIC EFI_USB_DEVICE_INFO  mDevInfo = {
  &mDevDesc,
  mCfgTable
};

STATIC PISTA_USBBLK_DEVICE_PATH  mBlkDevPath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    PISTA_USBBLK_VENDOR_DP_GUID
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC EFI_USBFN_IO_PROTOCOL  *mUsbfn            = NULL;
STATIC VOID                   *mEp0Buf           = NULL;
STATIC VOID                   *mTxBuf            = NULL;
STATIC VOID                   *mRxBuf            = NULL;
STATIC BOOLEAN                mControllerStarted = FALSE;
STATIC BOOLEAN                mActive            = FALSE;
STATIC BOOLEAN                mConfigured        = FALSE;
STATIC BOOLEAN                mConfigStatusDone  = FALSE;
STATIC UINT32                 mEvAttach          = 0;
STATIC UINT32                 mEvReset           = 0;
STATIC UINT32                 mEvSpeed           = 0;
STATIC UINT32                 mEvSetup           = 0;
STATIC UINT32                 mEvEp0Tx           = 0;
STATIC UINT32                 mEvEp0Rx           = 0;
STATIC UINT32                 mLastReq           = 0;
STATIC UINT32                 mSeq               = 1;
STATIC UINT64                 mTotalBlocks  = 0;
STATIC EFI_HANDLE             mBlkHandle    = NULL;
STATIC EFI_BLOCK_IO_MEDIA     mBlkMedia;

typedef EFI_STATUS (EFIAPI *QCOM_USBFN_SET_STALL_FN)(
  IN EFI_USBFN_IO_PROTOCOL         *This,
  IN UINT8                         EndpointIndex,
  IN EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN BOOLEAN                       State
  );

STATIC
VOID
PistaUsbStallEp0 (
  VOID
  )
{
  /* Qualcomm UsbfnDwc3Dxe stalls EP0 via Direction = DeviceRx (0), per UsbMsdDxe.efi */
  QCOM_USBFN_SET_STALL_FN  Fn = (QCOM_USBFN_SET_STALL_FN)(UINTN)mUsbfn->SetEndpointStallState;
  (VOID)Fn (mUsbfn, 0, EfiUsbEndpointDirectionDeviceRx, TRUE);
}

STATIC
VOID
PistaUsbHandleEp0TxDone (
  IN CONST EFI_USBFN_TRANSFER_RESULT  *Utr
  )
{
  UINTN  Zero;

  mEvEp0Tx++;
  if (Utr->TransferStatus != UsbTransferStatusComplete) {
    return;
  }

  if (Utr->BytesTransferred > 0) {
    /*
     * 3-stage Control IN data phase finished: Qualcomm UsbfnDwc3Dxe requires
     * an explicit 0-byte RX transfer on EP0 to complete the Host OUT status phase.
     */
    Zero = 0;
    (VOID)mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceRx, &Zero, mEp0Buf);
  } else if (mConfigured) {
    /* 2-stage Control OUT (e.g. SET_CONFIGURATION) 0-byte IN status phase finished */
    mConfigStatusDone = TRUE;
  }
}

STATIC
VOID
PistaUsbHandleSetup (
  IN CONST EFI_USB_DEVICE_REQUEST  *Req
  )
{
  UINTN  Len;
  UINT8  *Dst;

  mEvSetup++;
  mLastReq = ((UINT32)Req->Request << 16) | (UINT32)Req->Value;
  if ((Req->RequestType & 0x60) != 0) {
    /* Non-standard request: stall EP0 */
    PistaUsbStallEp0 ();
    return;
  }

  switch (Req->Request) {
    case USB_REQ_GET_DESCRIPTOR:
    {
      UINT8  DescType = (UINT8)(Req->Value >> 8);
      UINT8  DescIdx  = (UINT8)(Req->Value & 0xFF);
      Dst = (UINT8 *)mEp0Buf;
      Len = 0;

      if (DescType == USB_DESC_TYPE_DEVICE) {
        CopyMem (Dst, &mDevDesc, sizeof (mDevDesc));
        Len = sizeof (mDevDesc);
      } else if (DescType == USB_DESC_TYPE_CONFIG) {
        CopyMem (Dst, &mCfgDesc, sizeof (mCfgDesc));
        CopyMem (Dst + sizeof (mCfgDesc), &mIfDesc, sizeof (mIfDesc));
        CopyMem (Dst + sizeof (mCfgDesc) + sizeof (mIfDesc), &mEpOutDesc, sizeof (mEpOutDesc));
        CopyMem (Dst + sizeof (mCfgDesc) + sizeof (mIfDesc) + sizeof (mEpOutDesc), &mEpInDesc, sizeof (mEpInDesc));
        Len = mCfgDesc.TotalLength;
      } else if ((DescType == USB_DESC_TYPE_STRING) && (DescIdx == 0)) {
        Dst[0] = 4; Dst[1] = 3; Dst[2] = 0x09; Dst[3] = 0x04;
        Len = 4;
      } else {
        PistaUsbStallEp0 ();
        return;
      }

      if (Len > Req->Length) {
        Len = Req->Length;
      }

      mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceTx, &Len, mEp0Buf);
      break;
    }

    case USB_REQ_SET_CONFIG:
    {
      mConfigured       = (BOOLEAN)((Req->Value & 0xFF) != 0);
      mConfigStatusDone = FALSE;
      Len = 0;
      mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceTx, &Len, mEp0Buf);
      break;
    }

    case USB_REQ_GET_CONFIG:
    {
      ((UINT8 *)mEp0Buf)[0] = mConfigured ? 1 : 0;
      Len = (Req->Length < 1) ? Req->Length : 1;
      mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceTx, &Len, mEp0Buf);
      break;
    }

    case USB_REQ_GET_STATUS:
    {
      ((UINT8 *)mEp0Buf)[0] = 0x01; /* Self-powered */
      ((UINT8 *)mEp0Buf)[1] = 0x00;
      Len = (Req->Length < 2) ? Req->Length : 2;
      mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceTx, &Len, mEp0Buf);
      break;
    }

    default:
    {
      Len = 0;
      mUsbfn->Transfer (mUsbfn, 0, EfiUsbEndpointDirectionDeviceTx, &Len, mEp0Buf);
      break;
    }
  }
}

STATIC
EFI_STATUS
PistaUsbPumpTransfer (
  IN UINT8                         EpIndex,
  IN EFI_USBFN_ENDPOINT_DIRECTION  Dir,
  IN VOID                          *Buf,
  IN UINTN                         Len,
  IN UINTN                         TimeoutMs,
  OUT UINTN                        *ActualLen OPTIONAL
  )
{
  EFI_STATUS                 Status;
  UINTN                      XferLen;
  EFI_USBFN_MESSAGE          Msg;
  UINTN                      PayloadSize;
  EFI_USBFN_MESSAGE_PAYLOAD  Payload;
  UINTN                      ElapsedUs;

  XferLen = Len;
  Status = mUsbfn->Transfer (mUsbfn, EpIndex, Dir, &XferLen, Buf);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (ElapsedUs = 0; ElapsedUs < TimeoutMs * 1000; ElapsedUs += 100) {
    Msg         = EfiUsbMsgNone;
    PayloadSize = sizeof (Payload);
    ZeroMem (&Payload, sizeof (Payload));
    Status = mUsbfn->EventHandler (mUsbfn, &Msg, &PayloadSize, &Payload);
    if (!EFI_ERROR (Status) && (Msg != EfiUsbMsgNone)) {
      if (Msg == EfiUsbMsgSetupPacket) {
        PistaUsbHandleSetup (&Payload.udr);
      } else if (Msg == EfiUsbMsgBusEventAttach) {
        mEvAttach++;
      } else if (Msg == EfiUsbMsgBusEventReset) {
        mEvReset++;
      } else if (Msg == EfiUsbMsgBusEventSpeed) {
        mEvSpeed++;
      } else if ((Msg == EfiUsbMsgEndpointStatusChangedTx) && (Payload.utr.EndpointIndex == 0)) {
        PistaUsbHandleEp0TxDone (&Payload.utr);
      } else if ((Msg == EfiUsbMsgEndpointStatusChangedRx) && (Payload.utr.EndpointIndex == 0)) {
        mEvEp0Rx++;
      } else if (((Dir == EfiUsbEndpointDirectionDeviceTx) && (Msg == EfiUsbMsgEndpointStatusChangedTx)) ||
                 ((Dir == EfiUsbEndpointDirectionDeviceRx) && (Msg == EfiUsbMsgEndpointStatusChangedRx)))
      {
        if (Payload.utr.EndpointIndex == EpIndex) {
          if (ActualLen != NULL) {
            *ActualLen = Payload.utr.BytesTransferred;
          }

          return (Payload.utr.TransferStatus == UsbTransferStatusComplete) ? EFI_SUCCESS : EFI_ABORTED;
        }
      }
    } else {
      gBS->Stall (100);
    }
  }

  mUsbfn->AbortTransfer (mUsbfn, EpIndex, Dir);
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
PistaUsbBlkRpc (
  IN  UINT16          Op,
  IN  UINT64          Lba,
  IN  UINT32          Count,
  IN  VOID            *WriteData OPTIONAL,
  OUT VOID            *ReadData  OPTIONAL,
  OUT PISTA_BLK_RSP   *OutRsp    OPTIONAL,
  IN  UINTN           TimeoutMs
  )
{
  EFI_STATUS     Status;
  PISTA_BLK_REQ  *Req;
  PISTA_BLK_RSP  *Rsp;
  UINT32         Seq;
  UINTN          Got;
  UINTN          TotalRead;

  Seq = mSeq++;
  Req = (PISTA_BLK_REQ *)mTxBuf;
  ZeroMem (Req, sizeof (*Req));
  Req->Magic = PISTA_USBBLK_REQ_MAGIC;
  Req->Seq   = Seq;
  Req->Op    = Op;
  Req->Count = Count;
  Req->Lba   = Lba;

  Status = PistaUsbPumpTransfer (1, EfiUsbEndpointDirectionDeviceTx, mTxBuf, sizeof (*Req), TimeoutMs, &Got);
  if (EFI_ERROR (Status) || (Got != sizeof (*Req))) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  if ((Op == PISTA_USBBLK_OP_WRITE) && (WriteData != NULL) && (Count > 0)) {
    UINTN  NBytes = (UINTN)Count * PISTA_USBBLK_SECTOR_SIZE;
    CopyMem (mTxBuf, WriteData, NBytes);
    Status = PistaUsbPumpTransfer (1, EfiUsbEndpointDirectionDeviceTx, mTxBuf, NBytes, TimeoutMs, &Got);
    if (EFI_ERROR (Status) || (Got != NBytes)) {
      return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
    }
  }

  Status = PistaUsbPumpTransfer (1, EfiUsbEndpointDirectionDeviceRx, mRxBuf, sizeof (*Rsp), TimeoutMs, &Got);
  if (EFI_ERROR (Status) || (Got != sizeof (*Rsp))) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  Rsp = (PISTA_BLK_RSP *)mRxBuf;
  if ((Rsp->Magic != PISTA_USBBLK_RSP_MAGIC) || (Rsp->Seq != Seq) || (Rsp->Status != 0)) {
    return EFI_DEVICE_ERROR;
  }

  if (OutRsp != NULL) {
    CopyMem (OutRsp, Rsp, sizeof (*Rsp));
  }

  if ((Op == PISTA_USBBLK_OP_READ) && (ReadData != NULL) && (Count > 0)) {
    UINTN  Need = (UINTN)Count * PISTA_USBBLK_SECTOR_SIZE;
    TotalRead = 0;
    while (TotalRead < Need) {
      Got = 0;
      Status = PistaUsbPumpTransfer (1, EfiUsbEndpointDirectionDeviceRx, mRxBuf, Need - TotalRead, TimeoutMs, &Got);
      if (EFI_ERROR (Status) || (Got == 0)) {
        return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
      }

      CopyMem ((UINT8 *)ReadData + TotalRead, mRxBuf, Got);
      TotalRead += Got;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PistaUsbBlkReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PistaUsbBlkReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  UINTN       Remaining;
  UINT8       *Dst;
  EFI_LBA     CurLba;
  EFI_STATUS  Status;

  if ((Buffer == NULL) || ((BufferSize % PISTA_USBBLK_SECTOR_SIZE) != 0)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  Remaining = BufferSize / PISTA_USBBLK_SECTOR_SIZE;
  if ((Lba + Remaining) > mTotalBlocks) {
    return EFI_INVALID_PARAMETER;
  }

  Dst    = (UINT8 *)Buffer;
  CurLba = Lba;
  while (Remaining > 0) {
    UINT32  Chunk = (Remaining > PISTA_USBBLK_MAX_SECTORS) ? PISTA_USBBLK_MAX_SECTORS : (UINT32)Remaining;
    Status = PistaUsbBlkRpc (PISTA_USBBLK_OP_READ, CurLba, Chunk, NULL, Dst, NULL, 5000);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Dst       += (UINTN)Chunk * PISTA_USBBLK_SECTOR_SIZE;
    CurLba    += Chunk;
    Remaining -= Chunk;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PistaUsbBlkWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  UINTN       Remaining;
  UINT8       *Src;
  EFI_LBA     CurLba;
  EFI_STATUS  Status;

  if ((Buffer == NULL) || ((BufferSize % PISTA_USBBLK_SECTOR_SIZE) != 0)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }

  Remaining = BufferSize / PISTA_USBBLK_SECTOR_SIZE;
  if ((Lba + Remaining) > mTotalBlocks) {
    return EFI_INVALID_PARAMETER;
  }

  Src    = (UINT8 *)Buffer;
  CurLba = Lba;
  while (Remaining > 0) {
    UINT32  Chunk = (Remaining > PISTA_USBBLK_MAX_SECTORS) ? PISTA_USBBLK_MAX_SECTORS : (UINT32)Remaining;
    Status = PistaUsbBlkRpc (PISTA_USBBLK_OP_WRITE, CurLba, Chunk, Src, NULL, NULL, 5000);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    Src       += (UINTN)Chunk * PISTA_USBBLK_SECTOR_SIZE;
    CurLba    += Chunk;
    Remaining -= Chunk;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PistaUsbBlkFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return PistaUsbBlkRpc (PISTA_USBBLK_OP_FLUSH, 0, 0, NULL, NULL, NULL, 5000);
}

STATIC EFI_BLOCK_IO_PROTOCOL  mBlkIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mBlkMedia,
  PistaUsbBlkReset,
  PistaUsbBlkReadBlocks,
  PistaUsbBlkWriteBlocks,
  PistaUsbBlkFlushBlocks
};

EFI_STATUS
PistaUsbBlkStart (
  IN UINTN  TimeoutMs
  )
{
  EFI_STATUS                 Status;
  EFI_USBFN_MESSAGE          Msg;
  UINTN                      PayloadSize;
  EFI_USBFN_MESSAGE_PAYLOAD  Payload;
  PISTA_BLK_RSP              InfoRsp;
  UINTN                      WaitUs;

  if (mActive) {
    return EFI_SUCCESS;
  }

  Status = gBS->LocateProtocol (&gEfiUsbfnIoProtocolGuid, NULL, (VOID **)&mUsbfn);
  if (EFI_ERROR (Status) || (mUsbfn == NULL)) {
    /* Try starting Qualcomm UsbConfigDxe in Device mode (Core 0, Mode 4) */
    EFI_GUID  UsbCfgGuid = PISTA_USB_CONFIG_GUID;
    UINT64    *CfgVt     = NULL;
    typedef EFI_STATUS (EFIAPI *USB_CFG_START_FN)(VOID *This, UINT32 CoreNum, UINT32 ModeType);
    if (!EFI_ERROR (gBS->LocateProtocol (&UsbCfgGuid, NULL, (VOID **)&CfgVt)) && (CfgVt != NULL)) {
      USB_CFG_START_FN  StartFn = (USB_CFG_START_FN)(UINTN)CfgVt[10]; /* +0x50 = methods[9] */
      (VOID)StartFn (CfgVt, 0, 4);
      gBS->Stall (200000);
    }

    Status = gBS->LocateProtocol (&gEfiUsbfnIoProtocolGuid, NULL, (VOID **)&mUsbfn);
  }

  if (EFI_ERROR (Status) || (mUsbfn == NULL)) {
    Print (L"PistaUsbBlk: EFI_USBFN_IO_PROTOCOL not found (%r)\n", Status);
    return EFI_NOT_FOUND;
  }

  Status = mUsbfn->StartController (mUsbfn);
  if (EFI_ERROR (Status) && (Status != EFI_ALREADY_STARTED)) {
    Print (L"PistaUsbBlk: StartController failed (%r)\n", Status);
    return Status;
  }

  EFI_USBFN_PORT_TYPE        PortType;
  UINT32                     SnpsId;
  UINT32                     Dctl;
  UINT32                     Dsts;
  UINTN                      Try;

  mControllerStarted = TRUE;
  PortType = EfiUsbUnknownPort;
  (VOID)mUsbfn->DetectPort (mUsbfn, &PortType);

  if (EFI_ERROR (mUsbfn->AllocateTransferBuffer (mUsbfn, 1024, &mEp0Buf)) ||
      EFI_ERROR (mUsbfn->AllocateTransferBuffer (mUsbfn, PISTA_USBBLK_MAX_BYTES, &mTxBuf)) ||
      EFI_ERROR (mUsbfn->AllocateTransferBuffer (mUsbfn, PISTA_USBBLK_MAX_BYTES, &mRxBuf)))
  {
    Print (L"PistaUsbBlk: AllocateTransferBuffer failed\n");
    return EFI_OUT_OF_RESOURCES;
  }

  mConfigured       = FALSE;
  mConfigStatusDone = FALSE;
  mEvAttach         = 0;
  mEvReset          = 0;
  mEvSpeed          = 0;
  mEvSetup          = 0;
  mEvEp0Tx          = 0;
  mEvEp0Rx          = 0;
  mLastReq          = 0;

  Status = mUsbfn->ConfigureEnableEndpoints (mUsbfn, &mDevInfo);
  if (EFI_ERROR (Status)) {
    Print (L"PistaUsbBlk: ConfigureEnableEndpoints failed (%r)\n", Status);
    return Status;
  }

  Print (L"PistaUsbBlk: waiting up to %us for PC server (18d1:9090)...\n", (UINT32)(TimeoutMs / 1000));

  /* Pump USB enumeration events until host sends SET_CONFIGURATION (and EP0 status finishes) */
  for (WaitUs = 0; WaitUs < TimeoutMs * 1000 && !(mConfigured && mConfigStatusDone); WaitUs += 200) {
    Msg         = EfiUsbMsgNone;
    PayloadSize = sizeof (Payload);
    ZeroMem (&Payload, sizeof (Payload));
    Status = mUsbfn->EventHandler (mUsbfn, &Msg, &PayloadSize, &Payload);
    if (!EFI_ERROR (Status) && (Msg != EfiUsbMsgNone)) {
      if (Msg == EfiUsbMsgSetupPacket) {
        PistaUsbHandleSetup (&Payload.udr);
      } else if (Msg == EfiUsbMsgBusEventAttach) {
        mEvAttach++;
      } else if (Msg == EfiUsbMsgBusEventReset) {
        mEvReset++;
        mConfigured       = FALSE;
        mConfigStatusDone = FALSE;
      } else if (Msg == EfiUsbMsgBusEventSpeed) {
        mEvSpeed++;
      } else if ((Msg == EfiUsbMsgEndpointStatusChangedTx) && (Payload.utr.EndpointIndex == 0)) {
        PistaUsbHandleEp0TxDone (&Payload.utr);
      } else if ((Msg == EfiUsbMsgEndpointStatusChangedRx) && (Payload.utr.EndpointIndex == 0)) {
        mEvEp0Rx++;
      }
    } else {
      gBS->Stall (200);
    }
  }

  SnpsId = MmioRead32 ((UINTN)(PISTA_DWC3_BASE + PISTA_DWC3_GSNPSID));
  Dctl   = MmioRead32 ((UINTN)(PISTA_DWC3_BASE + PISTA_DWC3_DCTL));
  Dsts   = MmioRead32 ((UINTN)(PISTA_DWC3_BASE + PISTA_DWC3_DSTS));
  Print (
    L"PistaUsbBlk: id=0x%08x dsts=0x%06x port=%d ev(a=%d r=%d sp=%d stp=%d tx=%d rx=%d req=0x%06x cfg=%d)\n",
    SnpsId, Dsts, (UINT32)PortType, mEvAttach, mEvReset, mEvSpeed, mEvSetup, mEvEp0Tx, mEvEp0Rx, mLastReq, mConfigured ? 1 : 0
    );
  (VOID)Dctl;

  /* Handshake OP_INFO with tools/pista_usb_disk_server.py (retry on transient reset/abort) */
  ZeroMem (&InfoRsp, sizeof (InfoRsp));
  Status = EFI_TIMEOUT;
  for (Try = 0; Try < 5; Try++) {
    Status = PistaUsbBlkRpc (PISTA_USBBLK_OP_INFO, 0, 0, NULL, NULL, &InfoRsp, 2000);
    if (!EFI_ERROR (Status) && (InfoRsp.TotalBlocks > 0)) {
      break;
    }

    gBS->Stall (200000);
  }

  if (EFI_ERROR (Status) || (InfoRsp.TotalBlocks == 0)) {
    Print (L"PistaUsbBlk: no PC server response (%r), falling back to UFS\n", Status);
    return EFI_TIMEOUT;
  }

  mTotalBlocks               = InfoRsp.TotalBlocks;
  mBlkMedia.MediaId          = 1;
  mBlkMedia.RemovableMedia   = TRUE;
  mBlkMedia.MediaPresent     = TRUE;
  mBlkMedia.LogicalPartition = FALSE;
  mBlkMedia.ReadOnly         = FALSE;
  mBlkMedia.WriteCaching     = FALSE;
  mBlkMedia.BlockSize        = PISTA_USBBLK_SECTOR_SIZE;
  mBlkMedia.IoAlign          = 4;
  mBlkMedia.LastBlock        = mTotalBlocks - 1;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mBlkHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mBlkDevPath,
                  &gEfiBlockIoProtocolGuid,
                  &mBlkIo,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    Print (L"PistaUsbBlk: InstallBlockIo failed (%r)\n", Status);
    return Status;
  }

  gBS->ConnectController (mBlkHandle, NULL, NULL, TRUE);
  mActive = TRUE;

  Print (
    L"PistaUsbBlk: mounted PC virtual disk (%lu sectors, %lu MiB)\n",
    mTotalBlocks,
    (mTotalBlocks * PISTA_USBBLK_SECTOR_SIZE) / (1024ULL * 1024ULL)
    );
  return EFI_SUCCESS;
}

VOID
PistaUsbBlkDisconnectForOs (
  VOID
  )
{
  if (!mControllerStarted) {
    return;
  }

  /* Drop DWC3 RUN_STOP so PC sees clean disconnect while keeping USB PHY & clocks alive for Windows */
  MmioAnd32 ((UINTN)(PISTA_DWC3_BASE + PISTA_DWC3_DCTL), (UINT32)~PISTA_DWC3_DCTL_RUN_STOP);
}

BOOLEAN
PistaUsbBlkIsChildHandle (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Dp;
  VENDOR_DEVICE_PATH        *Vdp;

  if (!mActive || (Handle == NULL)) {
    return FALSE;
  }

  Dp = DevicePathFromHandle (Handle);
  if (Dp == NULL) {
    return FALSE;
  }

  if ((DevicePathType (Dp) == HARDWARE_DEVICE_PATH) &&
      (DevicePathSubType (Dp) == HW_VENDOR_DP) &&
      (DevicePathNodeLength (Dp) >= sizeof (VENDOR_DEVICE_PATH)))
  {
    Vdp = (VENDOR_DEVICE_PATH *)Dp;
    return CompareGuid (&Vdp->Guid, &mBlkDevPath.Vendor.Guid);
  }

  return FALSE;
}
