/** @file
  Windows-only OTG power, using the stock pista ADSP charger command contract.

  DT qcom,otg_boost_src=0 selects PMIC, not the EXTERNAL GPIO branch. Send
  USB property requests on PMIC_RTR_ADSP_APPS instead of guessing PMIC OTG
  registers or calling the stubbed PmicDxe SetVbusEn. See docs/re/04 and 05.

  The driver stays resident: even a timed-out asynchronous channel close must
  never leave GLINK pointing into an unloaded application. No dispatch, remote
  processor reset, partition write, or GPIO write is performed automatically.

  Copyright (c) 2026, pista UEFI contributors.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Pi/PiFirmwareFile.h>
#include <Pi/PiFirmwareVolume.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/FirmwareVolume2.h>
#include "../../Application/PistaAcpi/PistaUsbOtg.h"
#include "Glink.h"

#define BC_OWNER           0x800A
#define BC_REQUEST         1
#define BC_SUBSCRIBE       0x04
#define BC_NOTIFY          0x07
#define BC_USB_GET         0x32
#define BC_USB_SET         0x33
#define USB_ONLINE         0
#define USB_VOLT_NOW       1
#define USB_OTG_AP_ENABLE  0x11
#define USB_OTG_SWITCH     0x12
#define USB_CID_STATUS     0x15
#define USB_TYPEC_MODE     0x16
#define USB_OTG_VBUS       0x18
#define USB_OTG_CURRENT    0x40
#define OTG_CURRENT_MA     500  // Bring-up limit; stock board spec is 1250 mA.
#define POLL_US            10000
#define CHANNEL_POLLS      500
#define REQUEST_POLLS      250  // Stock charger request timeout: 2500 ms.
#define PISTA_USB_CONFIG_GUID \
  { 0xE722B03F, 0xB250, 0x42CE, { 0x8E, 0xBD, 0x5B, 0xD5, 0x18, 0x12, 0xD0, 0x37 } }

typedef struct {
  UINT32 Owner;
  UINT32 Type;
  UINT32 Opcode;
  UINT32 BatteryId;
  UINT32 Property;
  UINT32 Value;
} CHARGER_REQUEST;

typedef struct {
  UINT32 Owner;
  UINT32 Type;
  UINT32 Opcode;
  UINT32 Property;
  UINT32 Value;
  UINT32 Error;
} CHARGER_REPLY;

typedef struct {
  CHARGER_REQUEST Request;
  UINT32 NotifyExtra; // Subscription extends the request to 28 bytes.
  volatile BOOLEAN InFlight;
} TX_PACKET;

STATIC_ASSERT (sizeof (CHARGER_REQUEST) == 24, "stock charger request ABI");
STATIC_ASSERT (sizeof (CHARGER_REPLY) == 24, "stock charger reply ABI");

STATIC EFI_GUID mGlinkGuid = PISTA_GLINK_PROTOCOL_GUID;
STATIC EFI_GUID mGlinkDriverGuid = PISTA_GLINK_DRIVER_GUID;
STATIC EFI_GUID mOtgGuid = PISTA_USB_OTG_PROTOCOL_GUID;
STATIC EFI_GUID mUsbConfigGuid = PISTA_USB_CONFIG_GUID;
STATIC PISTA_GLINK_PROTOCOL *mGlink;
STATIC PISTA_GLINK_LINK_CONFIG mLink;
STATIC PISTA_GLINK_OPEN_CONFIG mOpen;
STATIC VOID *mChannel;
STATIC volatile BOOLEAN mLinkUp;
STATIC volatile BOOLEAN mConnected;
STATIC volatile BOOLEAN mClosed;
STATIC BOOLEAN mCloseRequested;
STATIC volatile BOOLEAN mWaiting;
STATIC volatile BOOLEAN mReplyReady;
STATIC UINTN mTxIntents[64];
STATIC UINTN mTxIntentCount;
STATIC BOOLEAN mIntentOverflow;
STATIC EFI_STATUS mReplyStatus;
STATIC UINT32 mExpectedOpcode;
STATIC UINT32 mExpectedProperty;
STATIC UINT32 mReplyValue;
STATIC TX_PACKET mPackets[8];
STATIC BOOLEAN mActive;
STATIC BOOLEAN mBusy;
STATIC BOOLEAN mExiting;
STATIC BOOLEAN mEbsSeen;
STATIC volatile BOOLEAN mSourceAttached;
STATIC VOID *mUsb;
STATIC UINT32 mSavedUsbMode;
STATIC BOOLEAN mUsbChanged;
STATIC BOOLEAN mBoostDirty;
STATIC UINT32 mSaved[4];
STATIC BOOLEAN mChanged[4];
STATIC CONST UINT32 mProperties[4] = {
  USB_OTG_AP_ENABLE, USB_TYPEC_MODE, USB_OTG_SWITCH, USB_OTG_CURRENT
};
STATIC EFI_EVENT mExitEvent;
STATIC EFI_EVENT mPollEvent;

STATIC EFI_STATUS EFIAPI PistaOtgStop (VOID);

STATIC
EFI_STATUS
GlinkResult (
  EFI_STATUS Status,
  INT32 RawStatus
  )
{
  return EFI_ERROR (Status) ? Status : ((RawStatus == 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR);
}

STATIC
VOID
EFIAPI
NotifyLink (
  CONST PISTA_GLINK_LINK_INFO *Info,
  VOID *Private
  )
{
  if (Info != NULL) {
    mLinkUp = (BOOLEAN)(Info->State == 0);
  }
}

STATIC
VOID
EFIAPI
NotifyState (
  VOID *Channel,
  CONST VOID *Private,
  UINT32 Event
  )
{
  mConnected = (BOOLEAN)(Event == 0);
  if (Event == 1) {
    mClosed = TRUE;
  }
}

STATIC
VOID
EFIAPI
NotifyTxDone (
  VOID *Channel,
  CONST VOID *Private,
  CONST VOID *PacketPrivate,
  CONST VOID *Data,
  UINTN Size
  )
{
  UINTN Index;

  for (Index = 0; Index < ARRAY_SIZE (mPackets); Index++) {
    if (PacketPrivate == &mPackets[Index]) {
      mPackets[Index].InFlight = FALSE;
      break;
    }
  }
}

STATIC
VOID
EFIAPI
NotifyRxIntent (
  VOID *Channel,
  CONST VOID *Private,
  UINTN Size
  )
{
  // Connected is not TX readiness. Native options=0 cannot request a missing
  // remote intent; wait for its advertisement/reuse notification instead.
  if (mTxIntentCount == ARRAY_SIZE (mTxIntents)) {
    mIntentOverflow = TRUE;
  } else {
    mTxIntents[mTxIntentCount++] = Size;
  }
}

STATIC
VOID
EFIAPI
NotifyRx (
  VOID *Channel,
  CONST VOID *Private,
  CONST VOID *PacketPrivate,
  CONST VOID *Data,
  UINTN Size,
  UINTN IntentSize
  )
{
  CHARGER_REPLY Reply;
  INT32 RawStatus;
  EFI_STATUS Status;

  ZeroMem (&Reply, sizeof (Reply));
  if ((Data != NULL) && (Size >= 12)) {
    CopyMem (&Reply, Data, MIN (Size, sizeof (Reply)));
    if ((Reply.Owner == BC_OWNER) && (Reply.Type == 2) &&
        (Reply.Opcode == BC_NOTIFY) && (Size == 16)) {
      if (Reply.Property == 0x50) {
        mSourceAttached = TRUE;
      } else if (Reply.Property == 0x51) {
        mSourceAttached = FALSE;
      }
    }

    if (mWaiting && !mReplyReady && (Reply.Owner == BC_OWNER) &&
        (Reply.Opcode == mExpectedOpcode)) {
      if ((mExpectedOpcode == BC_SUBSCRIBE) &&
          ((Reply.Type == BC_REQUEST) || (Reply.Type == 2))) {
        // Stock handle_message always ACKs opcode 4; no response payload
        // contract is published. Require its header and a bounded frame.
        mReplyStatus = ((Size >= 12) && (Size <= 28)) ? EFI_SUCCESS : EFI_PROTOCOL_ERROR;
        mReplyReady = TRUE;
      } else if ((Reply.Type == BC_REQUEST) &&
                 ((Size < 16) || (Reply.Property == mExpectedProperty))) {
        mReplyStatus = (Size != sizeof (Reply)) ? EFI_PROTOCOL_ERROR :
                       ((Reply.Error != 0) ? EFI_DEVICE_ERROR : EFI_SUCCESS);
        mReplyValue = Reply.Value;
        MemoryFence ();
        mReplyReady = TRUE;
      }
    }
  }

  // Release the original transport buffer, including unrelated notifications.
  RawStatus = -1;
  Status = mGlink->RxDone (Channel, Data, TRUE, &RawStatus);
  if (EFI_ERROR (GlinkResult (Status, RawStatus)) && mWaiting) {
    mReplyStatus = EFI_DEVICE_ERROR;
    mReplyReady = TRUE;
  }
}

STATIC
VOID
PollChannel (
  VOID
  )
{
  INT32 RawStatus;

  if ((mChannel != NULL) && !mClosed) {
    RawStatus = -1;
    mGlink->PollChannel (mChannel, &RawStatus);
  }
}

STATIC
EFI_STATUS
LoadGlink (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  EFI_HANDLE Driver;
  UINTN Count;
  UINTN Index;
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH File;
  EFI_DEVICE_PATH_PROTOCOL *Path;

  Status = gBS->LocateProtocol (&mGlinkGuid, NULL, (VOID **)&mGlink);
  Print (L"PistaOtg: [L1] LocateGlink=%r ptr=%p\\n", Status, mGlink);
  if (Status == EFI_NOT_FOUND) {
    Handles = NULL;
    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid,
                                      NULL, &Count, &Handles);
    Print (L"PistaOtg: [L2] LocateFV=%r count=%d\\n", Status, EFI_ERROR (Status) ? 0 : Count);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    EfiInitializeFwVolDevicepathNode (&File, &mGlinkDriverGuid);
    Status = EFI_NOT_FOUND;
    for (Index = 0; Index < Count; Index++) {
      Path = AppendDevicePathNode (DevicePathFromHandle (Handles[Index]), (EFI_DEVICE_PATH_PROTOCOL *)&File);
      Print (L"PistaOtg: [L3] FV[%d] path=%p\\n", Index, Path);
      if (Path == NULL) {
        Status = EFI_OUT_OF_RESOURCES;
        break;
      }

      Status = gBS->LoadImage (FALSE, gImageHandle, Path, NULL, 0, &Driver);
      Print (L"PistaOtg: [L4] LoadImage[%d]=%r handle=%p\\n", Index, Status, EFI_ERROR (Status) ? NULL : Driver);
      FreePool (Path);
      if (EFI_ERROR (Status)) {
        continue;
      }

      Status = gBS->StartImage (Driver, NULL, NULL);
      Print (L"PistaOtg: [L5] StartImage=%r\\n", Status);
      if (EFI_ERROR (Status)) {
        gBS->UnloadImage (Driver);
      } else {
        Status = gBS->LocateProtocol (&mGlinkGuid, NULL, (VOID **)&mGlink);
        Print (L"PistaOtg: [L6] LocateGlinkAfterStart=%r ptr=%p\\n", Status, mGlink);
      }

      break;
    }

    FreePool (Handles);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((mGlink == NULL) || (mGlink->Revision != 0x10001) ||
      (mGlink->RegisterLink == NULL) || (mGlink->UnregisterLink == NULL) ||
      (mGlink->Open == NULL) || (mGlink->Close == NULL) ||
      (mGlink->Tx == NULL) || (mGlink->QueueRxIntent == NULL) ||
      (mGlink->RxDone == NULL) || (mGlink->PollLink == NULL) ||
      (mGlink->PollChannel == NULL)) {
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
OpenCharger (
  VOID
  )
{
  EFI_STATUS Status;
  INT32 RawStatus;
  UINT32 Pending;
  UINTN Index;

  Status = LoadGlink ();
  Print (L"PistaOtg: [G1] LoadGlink=%r\\n", Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&mLink, sizeof (mLink));
  mLink.Version = 1;
  mLink.Transport = "SMEM";
  mLink.Remote = "lpass";
  mLink.Notify = NotifyLink;
  mLinkUp = FALSE;
  RawStatus = -1;
  Status = mGlink->RegisterLink (&mLink, NULL, &RawStatus);
  Status = GlinkResult (Status, RawStatus);
  Print (L"PistaOtg: [G2] RegisterLink=%r raw=%d handle=%p\\n", Status, RawStatus, mLink.Handle);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; (Index < CHANNEL_POLLS) && !mLinkUp; Index++) {
    RawStatus = -1;
    Pending = 0;
    mGlink->PollLink (mLink.Handle, &Pending, &RawStatus);
    gBS->Stall (POLL_US);
  }

  if (!mLinkUp) {
    Print (L"PistaOtg: [G3] link poll timeout\\n");
    Print (L"PistaOtg: ADSP link unavailable; no OTG commands sent\n");
    return EFI_TIMEOUT;
  }

  Print (L"PistaOtg: [G3] link up\\n");
  ZeroMem (&mOpen, sizeof (mOpen));
  mOpen.Transport = "SMEM";
  mOpen.Remote = "lpass";
  mOpen.Name = "PMIC_RTR_ADSP_APPS";
  mOpen.NotifyRx = NotifyRx;
  mOpen.NotifyTxDone = NotifyTxDone;
  mOpen.NotifyState = NotifyState;
  mOpen.NotifyRxIntent = NotifyRxIntent;
  mConnected = FALSE;
  mSourceAttached = FALSE;
  mClosed = FALSE;
  mCloseRequested = FALSE;
  mTxIntentCount = 0;
  mIntentOverflow = FALSE;
  RawStatus = -1;
  Status = mGlink->Open (&mOpen, &mChannel, &RawStatus);
  Status = GlinkResult (Status, RawStatus);
  Print (L"PistaOtg: [G4] Open=%r raw=%d channel=%p\\n", Status, RawStatus, mChannel);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; (Index < CHANNEL_POLLS) && !mConnected && !mClosed; Index++) {
    PollChannel ();
    gBS->Stall (POLL_US);
  }

  if (!mConnected) {
    Print (L"PistaOtg: [G5] channel connect timeout\\n");
    return EFI_TIMEOUT;
  }

  Print (L"PistaOtg: [G5] channel connected\\n");
  // Same count and size as the bundled PmicGlinkDxe state callback.
  for (Index = 0; Index < 6; Index++) {
    RawStatus = -1;
    Status = mGlink->QueueRxIntent (mChannel, NULL, 4096, &RawStatus);
    Status = GlinkResult (Status, RawStatus);
    Print (L"PistaOtg: [G6] QueueRxIntent[%d]=%r raw=%d\\n", Index, Status, RawStatus);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  Print (L"PistaOtg: [G7] local RX intents ready; remote TX intents=%d\\n", mTxIntentCount);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Property (
  UINT32 Opcode,
  UINT32 Id,
  UINT32 Value,
  UINT32 *Result
  )
{
  TX_PACKET *Packet;
  UINTN Index;
  UINTN Poll;
  UINTN Intent;
  UINTN Size;
  EFI_STATUS Status;
  INT32 RawStatus;

  if ((mChannel == NULL) || !mConnected || mClosed) {
    return EFI_NOT_READY;
  }

  Size = (Opcode == BC_SUBSCRIBE) ? 28 : sizeof (CHARGER_REQUEST);
  Intent = mTxIntentCount;
  for (Poll = 0; Poll < REQUEST_POLLS; Poll++) {
    if (mIntentOverflow) {
      return EFI_OUT_OF_RESOURCES;
    }

    // Match native glink_use_remote_intent: the first queued intent that
    // fits the packet. Separate 24/28-byte counters could consume a different
    // class than native and incorrectly promise space for the subscription.
    for (Intent = 0; Intent < mTxIntentCount; Intent++) {
      if (mTxIntents[Intent] >= Size) {
        break;
      }
    }

    if (Intent < mTxIntentCount) {
      break;
    }

    if (!mConnected || mClosed) {
      return EFI_NOT_READY;
    }

    PollChannel ();
    gBS->Stall (POLL_US);
  }

  if (Poll == REQUEST_POLLS) {
    Print (L"PistaOtg: no remote TX intent for op=%x prop=%x\n", Opcode, Id);
    return EFI_TIMEOUT;
  }

  Packet = NULL;
  for (Index = 0; Index < ARRAY_SIZE (mPackets); Index++) {
    if (!mPackets[Index].InFlight) {
      Packet = &mPackets[Index];
      break;
    }
  }

  if (Packet == NULL) {
    return EFI_NOT_READY;
  }

  Packet->Request.Owner = BC_OWNER;
  Packet->Request.Type = (Opcode == BC_SUBSCRIBE) ? 2 : BC_REQUEST;
  Packet->Request.Opcode = Opcode;
  Packet->Request.BatteryId = 0;
  Packet->Request.Property = Id;
  Packet->Request.Value = Value;
  Packet->NotifyExtra = 0;
  mExpectedOpcode = Opcode;
  mExpectedProperty = Id;
  mReplyReady = FALSE;
  mWaiting = TRUE;
  mReplyStatus = EFI_TIMEOUT;
  // Tx may bind Data to a pending intent before its transport reports an
  // error. Keep this buffer immutable until TxDone or local close ACK even
  // on failure; never retry/recycle it merely because Tx returned nonzero.
  for (Index = Intent + 1; Index < mTxIntentCount; Index++) {
    mTxIntents[Index - 1] = mTxIntents[Index];
  }
  mTxIntentCount--;

  Packet->InFlight = TRUE;
  RawStatus = -1;
  Status = mGlink->Tx (mChannel, Packet, &Packet->Request, Size, 0, &RawStatus);
  Status = GlinkResult (Status, RawStatus);

  if (!EFI_ERROR (Status)) {
    for (Poll = 0; (Poll < REQUEST_POLLS) && !mReplyReady && mConnected && !mClosed; Poll++) {
      PollChannel ();
      gBS->Stall (POLL_US);
    }

    Status = mReplyReady ? mReplyStatus : EFI_TIMEOUT;
    if (!EFI_ERROR (Status) && (Result != NULL)) {
      *Result = mReplyValue;
    }
  }

  mWaiting = FALSE;
  if (EFI_ERROR (Status)) {
    Print (L"PistaOtg: GLINK op=%x prop=%x failed: %r\n", Opcode, Id, Status);
  }

  return Status;
}

STATIC
EFI_STATUS
CloseCharger (
  VOID
  )
{
  EFI_STATUS Status;
  INT32 RawStatus;
  UINTN Index;

  if (mChannel != NULL) {
    Status = EFI_SUCCESS;
    if (!mClosed) {
      if (!mCloseRequested) {
        // Native Close moves the channel to closing state before its ACK.
        // A repeated Close there returns -7 and prevents late ACK polling.
        // Even a transport error may follow that state transition.
        mCloseRequested = TRUE;
        RawStatus = -1;
        Status = mGlink->Close (mChannel, &RawStatus);
        Status = GlinkResult (Status, RawStatus);
      }

      for (Index = 0; (Index < CHANNEL_POLLS) && !mClosed; Index++) {
        PollChannel ();
        gBS->Stall (POLL_US);
      }
    }

    if (!mClosed) {
      return EFI_ERROR (Status) ? Status : EFI_TIMEOUT;
    }

    mChannel = NULL;
    mCloseRequested = FALSE;
    ZeroMem (mPackets, sizeof (mPackets));
  }

  if ((mGlink != NULL) && (mLink.Handle != NULL)) {
    RawStatus = -1;
    Status = mGlink->UnregisterLink (mLink.Handle, &RawStatus);
    Status = GlinkResult (Status, RawStatus);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    mLink.Handle = NULL;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
StopInternal (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_STATUS FirstError;
  UINT32 Value;
  UINTN Index;

  mActive = FALSE;
  FirstError = EFI_SUCCESS;
  if (mBoostDirty) {
    // Mark dirty BEFORE enable is sent: a lost ACK may still mean power is on.
    Status = Property (BC_USB_SET, USB_OTG_VBUS, 0, NULL);
    if (!EFI_ERROR (Status)) {
      // A fresh GET is essential: a late SET ACK alone cannot prove shutdown.
      Status = Property (BC_USB_GET, USB_OTG_VBUS, 0, &Value);
      if (!EFI_ERROR (Status) && (Value != 0)) {
        Status = EFI_DEVICE_ERROR;
      }
    }

    if (EFI_ERROR (Status)) {
      Print (L"PistaOtg: shutdown UNCONFIRMED: %r\n", Status);
      return Status; // Retain ownership for explicit Stop and one EBS fallback.
    }

    mBoostDirty = FALSE;
    Print (L"PistaOtg: PMIC boost OFF (read back)\n");
  }

  // Restore only properties this driver attempted to change, in reverse order.
  // On transport failure retain the ownership flags for the next Stop/EBS call.
  for (Index = ARRAY_SIZE (mProperties); Index-- > 0;) {
    if (mChanged[Index]) {
      Status = Property (BC_USB_SET, mProperties[Index], mSaved[Index], NULL);
      if (!EFI_ERROR (Status)) {
        Status = Property (BC_USB_GET, mProperties[Index], 0, &Value);
        if (!EFI_ERROR (Status) && (Value != mSaved[Index])) {
          Status = EFI_DEVICE_ERROR;
        }
      }

      if (EFI_ERROR (Status)) {
        if (!EFI_ERROR (FirstError)) {
          FirstError = Status;
        }
      } else {
        mChanged[Index] = FALSE;
      }
    }
  }

  if (mUsbChanged && !mBoostDirty && !mExiting) {
    typedef EFI_STATUS (EFIAPI *USB_START)(VOID *, UINT32, UINT32);
    USB_START Restore = (USB_START)((VOID **)mUsb)[0x50 / sizeof (VOID *)];
    Status = Restore (mUsb, 0, mSavedUsbMode);
    if (EFI_ERROR (Status)) {
      if (!EFI_ERROR (FirstError)) {
        FirstError = Status;
      }
    } else {
      mUsbChanged = FALSE;
    }
  }

  if (!EFI_ERROR (FirstError)) {
    FirstError = CloseCharger ();
  }

  return FirstError;
}

STATIC
EFI_STATUS
CheckUnpowered (
  VOID
  )
{
  EFI_STATUS Status;
  UINT32 Online;
  UINT32 Microvolts;

  Status = Property (BC_USB_GET, USB_ONLINE, 0, &Online);
  if (!EFI_ERROR (Status)) {
    Status = Property (BC_USB_GET, USB_VOLT_NOW, 0, &Microvolts);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Online != 0) || (Microvolts > 800000)) {
    Print (L"PistaOtg: external VBUS present; refusing to source\n");
    return EFI_ACCESS_DENIED;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
FindUsbController (
  OUT VOID **Usb
  )
{
  EFI_STATUS Status;
  EFI_HANDLE *Handles;
  UINTN Count;
  UINTN Index;
  UINT32 Selector;
  VOID *Candidate;

  *Usb = NULL;
  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Candidate);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Candidate != NULL) {
    CopyMem (&Selector, (UINT8 *)Candidate + 0x88, sizeof (Selector));
    if (Selector == 0) {
      *Usb = Candidate;
      return EFI_SUCCESS;
    }
  }

  Handles = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &mUsbConfigGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EFI_NOT_FOUND;
  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &mUsbConfigGuid, &Candidate)) &&
        (Candidate != NULL)) {
      CopyMem (&Selector, (UINT8 *)Candidate + 0x88, sizeof (Selector));
      if (Selector == 0) {
        *Usb = Candidate;
        Status = EFI_SUCCESS;
        break;
      }
    }
  }

  FreePool (Handles);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
StartInternal (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_STATUS CleanupStatus;
  VOID *Usb;
  UINT64 Revision;
  UINT32 Value;
  UINT32 Cid;
  UINTN Index;
  typedef EFI_STATUS (EFIAPI *USB_START)(VOID *, UINT32, UINT32);
  USB_START StartHost;

  if (mActive) {
    return EFI_ALREADY_STARTED;
  }

  // An earlier failed close/write must be resolved before overwriting state.
  Status = StopInternal ();
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // This Mu core never signals BeforeExitBootServices again after its first
  // attempt, including when that loader ultimately returns to the menu. Do
  // not start another power session without its shutdown fallback.
  if (mEbsSeen) {
    Print (L"PistaOtg: reboot required after an ExitBootServices attempt\n");
    return EFI_ABORTED;
  }

  Usb = NULL;
  Status = FindUsbController (&Usb);
  if (EFI_ERROR (Status) || (Usb == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  CopyMem (&Revision, Usb, sizeof (Revision));
  StartHost = (USB_START)((VOID **)Usb)[0x50 / sizeof (VOID *)];
  if ((Revision != 0x20001) || (StartHost == NULL)) {
    return EFI_UNSUPPORTED;
  }

  CopyMem (&mSavedUsbMode, (UINT8 *)Usb + 0x8C, sizeof (mSavedUsbMode));
  if ((mSavedUsbMode != 1) && (mSavedUsbMode != 4)) {
    return EFI_UNSUPPORTED;
  }

  mUsb = Usb;

  Print (L"PistaOtg: opening ADSP charger (PMIC source=0)\n");
  Status = OpenCharger ();
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Status = CheckUnpowered ();
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Status = Property (BC_USB_GET, USB_OTG_VBUS, 0, &Value);
  if (EFI_ERROR (Status) || (Value != 0)) {
    if (!EFI_ERROR (Status)) {
      Status = EFI_ACCESS_DENIED; // Existing boost belongs to somebody else.
    }
    goto Fail;
  }

  for (Index = 0; Index < ARRAY_SIZE (mProperties); Index++) {
    Status = Property (BC_USB_GET, mProperties[Index], 0, &mSaved[Index]);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }
  }

  Status = Property (BC_SUBSCRIBE, 0, 0, NULL);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  mChanged[0] = TRUE;
  Status = Property (BC_USB_SET, USB_OTG_AP_ENABLE, 1, NULL);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Status = Property (BC_USB_GET, USB_CID_STATUS, 0, &Cid);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  // Match stock otg_init_work: CID != 0 enables CC DRP. Do not force source
  // while an external sink/charger connection is being reported.
  if (Cid != 0) {
    mChanged[1] = TRUE;
    Status = Property (BC_USB_SET, USB_TYPEC_MODE, 0, NULL);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }
  }

  mChanged[2] = TRUE;
  Status = Property (BC_USB_SET, USB_OTG_SWITCH, 1, NULL);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Print (L"PistaOtg: waiting for OTG source attachment (ADSP notification 0x50)\n");
  for (Index = 0; (Index < CHANNEL_POLLS) && !mSourceAttached && mConnected; Index++) {
    PollChannel ();
    gBS->Stall (POLL_US);
  }

  if (!mSourceAttached) {
    Status = EFI_NOT_READY;
    Print (L"PistaOtg: source attachment not confirmed; boost remains off\n");
    goto Fail;
  }

  mChanged[3] = TRUE;
  Status = Property (BC_USB_SET, USB_OTG_CURRENT, OTG_CURRENT_MA, NULL);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  Status = CheckUnpowered (); // Recheck immediately before enabling PMIC boost.
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  if (!mSourceAttached) {
    Status = EFI_NOT_READY;
    goto Fail;
  }

  mBoostDirty = TRUE;
  Status = Property (BC_USB_SET, USB_OTG_VBUS, 1, NULL);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  // ACK is not evidence of voltage: require a fresh 4.4..5.5 V reading.
  for (Index = 0; Index < 50; Index++) {
    Status = Property (BC_USB_GET, USB_VOLT_NOW, 0, &Value);
    if (EFI_ERROR (Status)) {
      goto Fail;
    }

    if (!mSourceAttached) {
      Status = EFI_NOT_READY;
      goto Fail;
    }

    if ((Value >= 4400000) && (Value <= 5500000)) {
      break;
    }

    gBS->Stall (POLL_US);
  }

  if (Index == 50) {
    Status = EFI_DEVICE_ERROR;
    Print (L"PistaOtg: boost ACK received but VBUS=%u mV\n", Value / 1000);
    goto Fail;
  }

  Print (L"PistaOtg: VBUS=%u mV, limit=%u mA; starting host\n", Value / 1000, OTG_CURRENT_MA);
  mUsbChanged = TRUE; // A failed call can have partially changed controllers.
  Status = StartHost (Usb, 0, 1);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  mActive = TRUE;
  return EFI_SUCCESS;

Fail:
  CleanupStatus = StopInternal ();
  if (EFI_ERROR (CleanupStatus)) {
    Print (L"PistaOtg: cleanup incomplete: %r (resident retry retained)\n", CleanupStatus);
  }

  return Status;
}

STATIC
EFI_STATUS
EFIAPI
PistaOtgStop (
  VOID
  )
{
  EFI_STATUS Status;

  if (mBusy) {
    return EFI_NOT_READY;
  }

  mBusy = TRUE;
  Status = StopInternal ();
  mBusy = FALSE;
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
PistaOtgStart (
  VOID
  )
{
  EFI_STATUS Status;

  if (mBusy) {
    return EFI_NOT_READY;
  }

  mBusy = TRUE;
  Status = StartInternal ();
  mBusy = FALSE;
  return Status;
}

STATIC
VOID
EFIAPI
PollOtg (
  EFI_EVENT Event,
  VOID *Context
  )
{
  if (mActive && !mBusy) {
    mBusy = TRUE;
    PollChannel ();
    if (!mConnected || !mSourceAttached) {
      (VOID)StopInternal ();
    }

    mBusy = FALSE;
  }
}

STATIC
VOID
EFIAPI
BeforeExitBootServices (
  EFI_EVENT Event,
  VOID *Context
  )
{
  // This Mu event runs only ONCE, before memory-map validation. GLINK may
  // allocate/free memory, so the loader must obtain a new map and retry EBS.
  // It is a best-effort fallback, not a guarantee if the remote service fails.
  // Preserve the host data role for OS handover; menu returns restore it.
  mEbsSeen = TRUE;
  mExiting = TRUE;
  gBS->SetTimer (mPollEvent, TimerCancel, 0);
  if (EFI_ERROR (PistaOtgStop ())) {
    Print (L"PistaOtg: WARNING: power shutdown unconfirmed at OS handover\n");
  }

  // EBS can fail and the loader can return. Keep the handover policy scoped
  // to this callback so a normal menu Stop can still restore the data role.
  mExiting = FALSE;
}

EFI_STATUS
EFIAPI
PistaUsbOtgEntry (
  EFI_HANDLE ImageHandle,
  EFI_SYSTEM_TABLE *SystemTable
  )
{
  STATIC PISTA_USB_OTG_PROTOCOL Protocol = { 1, PistaOtgStart, PistaOtgStop };
  EFI_STATUS Status;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                              BeforeExitBootServices, NULL,
                              &gEfiEventBeforeExitBootServicesGuid, &mExitEvent);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                             PollOtg, NULL, &mPollEvent);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mExitEvent);
    return Status;
  }

  Status = gBS->SetTimer (mPollEvent, TimerPeriodic, 1000000); // 100 ms
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mPollEvent);
    gBS->CloseEvent (mExitEvent);
    return Status;
  }

  Status = gBS->InstallProtocolInterface (&ImageHandle, &mOtgGuid, EFI_NATIVE_INTERFACE, &Protocol);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mPollEvent);
    gBS->CloseEvent (mExitEvent);
  }

  return Status;
}
