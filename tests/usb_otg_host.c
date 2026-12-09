/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Host fault-injection tests for the actual PistaUsbOtgDxe implementation.
 *
 * No fake UEFI headers and no copy of the driver algorithm are used. The Python
 * runner compiles this translation unit against MdePkg Include + X64, retaining
 * EFI_STATUS and the x64 EFI calling convention. Each scenario is a new process.
 * Only the firmware boundary (boot services, libraries, GLINK and USB_CONFIG)
 * is mocked. Transport replies are delivered by PollChannel, never by sleeping.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdatomic.h>

/* libc and EDK2 spell NULL differently; retain the latter after inclusion. */
#undef NULL
#include "../overlay/Platforms/Realme/pistaPkg/Drivers/PistaUsbOtgDxe/PistaUsbOtgDxe.c"

/* Independent wire constants intentionally do not use the driver's macros. */
enum {
  W_OWNER = 0x800a, W_REQUEST = 1, W_SUBSCRIBE = 4, W_NOTIFY = 7,
  W_GET = 0x32, W_SET = 0x33,
  W_ONLINE = 0, W_VOLTAGE = 1, W_AP = 0x11, W_SWITCH = 0x12,
  W_CID = 0x15, W_TYPEC = 0x16, W_VBUS = 0x18, W_CURRENT = 0x40,
  MAX_EVENTS = 8192, MAX_TX = 1024
};
typedef struct {
  UINT32 owner, type, opcode, battery, property, value;
} WIRE_REQUEST;
typedef struct {
  UINT32 owner, type, opcode, property, value, error;
} WIRE_REPLY;
typedef struct {
  char kind;
  UINT32 opcode, property, value;
} TRACE;
typedef struct {
  CONST VOID *private;
  CONST VOID *data;
  WIRE_REQUEST saved;
  UINT32 extra;
  UINTN size;
  UINTN intent_size;
  BOOLEAN done;
  BOOLEAN held;
} SENT_PACKET;

_Static_assert(sizeof(EFI_STATUS) == 8, "real 64-bit EFI_STATUS required");
_Static_assert(sizeof(CHAR16) == 2, "real UTF-16 UEFI CHAR16 required");
_Static_assert(sizeof(L"x"[0]) == 2, "compile with -fshort-wchar");
_Static_assert(sizeof(WIRE_REQUEST) == 24, "stock request ABI");
_Static_assert(sizeof(WIRE_REPLY) == 24, "stock reply ABI");

static const char *Case;
static TRACE Events[MAX_EVENTS];
static size_t EventCount;
static SENT_PACKET Sent[MAX_TX];
static size_t SentCount;
static UINT32 Props[0x41];
static UINT32 SavedAp = 7, SavedTypec = 2, SavedSwitch = 9, SavedCurrent = 875;
static BOOLEAN Power;
static BOOLEAN RestoreFailed;
static BOOLEAN FaultConsumed;
static BOOLEAN ClosePending;
static BOOLEAN TransportClosed;
static BOOLEAN HoldClose;
static BOOLEAN HoldEnableTx;
static BOOLEAN AckPending;
static BOOLEAN ConnectedSent;
static BOOLEAN InitialIntentsAdvertised;
static UINTN RemoteIntents[64];
static unsigned RemoteIntentCount, ChannelPolls;
static BOOLEAN SourcePending;
static BOOLEAN DetachPending;
static BOOLEAN TimerReentered;
static BOOLEAN TimerArmed;
static unsigned TimerCancels;
static CONST VOID *RxData;
static BOOLEAN ReplySuppressed;
static WIRE_REPLY PendingReply;
static UINTN PendingSize;
static unsigned Polls;
static unsigned Registers, Unregisters, Opens, Closes, Hosts, Intents, RxReleases;
static unsigned LoadImages;
static EFI_EVENT_NOTIFY EbsNotify;
static VOID *EbsContext;
static EFI_EVENT_NOTIFY TimerNotify;
static VOID *TimerContext;
static PISTA_USB_OTG_PROTOCOL *Installed;
static PISTA_GLINK_LINK_CONFIG *CapturedLink;
static PISTA_GLINK_OPEN_CONFIG *CapturedOpen;
static PISTA_GLINK_OPEN_CONFIG OpenSnapshot;
static PISTA_GLINK_LINK_CONFIG LinkSnapshot;
static int ChannelToken, LinkToken, EventToken, TimerToken, ImageToken;
static UINT64 UsbConfig[0xf8 / 8];
static EFI_BOOT_SERVICES BootServices;
static PISTA_GLINK_PROTOCOL Glink;

EFI_BOOT_SERVICES *gBS = &BootServices;
EFI_SYSTEM_TABLE *gST;
EFI_HANDLE gImageHandle = &ImageToken;
EFI_GUID gEfiFirmwareVolume2ProtocolGuid = EFI_FIRMWARE_VOLUME2_PROTOCOL_GUID;
EFI_GUID gEfiEventBeforeExitBootServicesGuid = EFI_EVENT_GROUP_BEFORE_EXIT_BOOT_SERVICES;

static void Fail(const char *Condition, const char *File, int Line)
{
  size_t Index;
  fprintf(stderr, "FAIL %s: %s (%s:%d)\n", Case, Condition, File, Line);
  for (Index = 0; Index < EventCount; Index++) {
    TRACE *E = &Events[Index];
    fprintf(stderr, "  %04zu %c op=%02x prop=%02x value=%u\n", Index,
            E->kind, E->opcode, E->property, E->value);
  }
  exit(1);
}
#define CHECK(Condition) do { if (!(Condition)) Fail(#Condition, __FILE__, __LINE__); } while (0)
#define STATUS(Actual, Expected) CHECK((Actual) == (Expected))

static BOOLEAN Is(const char *Name) { return (BOOLEAN)(strcmp(Case, Name) == 0); }

static void Record(char Kind, UINT32 Op, UINT32 Prop, UINT32 Value)
{
  CHECK(EventCount < MAX_EVENTS);
  Events[EventCount++] = (TRACE){Kind, Op, Prop, Value};
}

static size_t FindAfter(size_t Begin, char Kind, UINT32 Op, UINT32 Prop, UINT32 Value)
{
  size_t Index;
  for (Index = Begin; Index < EventCount; Index++) {
    TRACE *E = &Events[Index];
    if (E->kind == Kind && E->opcode == Op && E->property == Prop && E->value == Value)
      return Index;
  }
  Fail("required event missing", __FILE__, __LINE__);
  return 0;
}

static unsigned Count(char Kind, UINT32 Op, UINT32 Prop)
{
  size_t Index;
  unsigned Total = 0;
  for (Index = 0; Index < EventCount; Index++)
    if (Events[Index].kind == Kind && Events[Index].opcode == Op && Events[Index].property == Prop)
      Total++;
  return Total;
}

static unsigned Writes(void)
{
  size_t Index;
  unsigned Total = 0;
  for (Index = 0; Index < EventCount; Index++)
    if (Events[Index].kind == 'T' && Events[Index].opcode == W_SET) Total++;
  return Total;
}

/* These library mocks retain the exact declarations from the EDK2 headers. */
VOID *EFIAPI CopyMem(VOID *Destination, CONST VOID *Source, UINTN Length)
{ return memmove(Destination, Source, (size_t)Length); }
VOID *EFIAPI ZeroMem(VOID *Buffer, UINTN Length)
{ return memset(Buffer, 0, (size_t)Length); }
VOID EFIAPI MemoryFence(VOID)
{ atomic_thread_fence(memory_order_seq_cst); }
UINTN EFIAPI Print(CONST CHAR16 *Format, ...)
{ (void)Format; return 0; }
VOID EFIAPI FreePool(VOID *Buffer)
{ free(Buffer); }
VOID EFIAPI EfiInitializeFwVolDevicepathNode(
  MEDIA_FW_VOL_FILEPATH_DEVICE_PATH *Node, CONST EFI_GUID *Guid)
{
  (void)Node; (void)Guid;
  CHECK(!"GLINK was installed: firmware-volume loading must not be used");
}
EFI_DEVICE_PATH_PROTOCOL *EFIAPI DevicePathFromHandle(EFI_HANDLE Handle)
{
  (void)Handle;
  CHECK(!"GLINK was installed: device-path lookup must not be used");
  return NULL;
}
EFI_DEVICE_PATH_PROTOCOL *EFIAPI AppendDevicePathNode(
  CONST EFI_DEVICE_PATH_PROTOCOL *Path, CONST EFI_DEVICE_PATH_PROTOCOL *Node)
{
  (void)Path; (void)Node;
  CHECK(!"GLINK was installed: device-path allocation must not be used");
  return NULL;
}

static EFI_STATUS EFIAPI MockLocate(EFI_GUID *Guid, VOID *Registration, VOID **Interface)
{
  (void)Registration;
  if (memcmp(Guid, &mGlinkGuid, sizeof(*Guid)) == 0) {
    *Interface = &Glink;
    return EFI_SUCCESS;
  }
  if (memcmp(Guid, &mUsbConfigGuid, sizeof(*Guid)) == 0) {
    *Interface = UsbConfig;
    return EFI_SUCCESS;
  }
  *Interface = NULL;
  return EFI_NOT_FOUND;
}

static EFI_STATUS EFIAPI UnexpectedLoadImage(BOOLEAN BootPolicy, EFI_HANDLE Parent,
  EFI_DEVICE_PATH_PROTOCOL *Path, VOID *Source, UINTN Size, EFI_HANDLE *Image)
{
  (void)BootPolicy; (void)Parent; (void)Path; (void)Source; (void)Size; (void)Image;
  LoadImages++;
  CHECK(!"unexpected firmware image load");
  return EFI_UNSUPPORTED;
}

static EFI_STATUS EFIAPI MockStall(UINTN Microseconds)
{ CHECK(Microseconds > 0); return EFI_SUCCESS; }

static EFI_STATUS EFIAPI MockCreateEventEx(UINT32 Type, EFI_TPL Tpl,
  EFI_EVENT_NOTIFY Notify, CONST VOID *Context, CONST EFI_GUID *Group, EFI_EVENT *Event)
{
  CHECK(Type == EVT_NOTIFY_SIGNAL);
  CHECK(Tpl == TPL_CALLBACK);
  CHECK(memcmp(Group, &gEfiEventBeforeExitBootServicesGuid, sizeof(*Group)) == 0);
  CHECK(Notify != NULL);
  EbsNotify = Notify;
  EbsContext = (VOID *)Context;
  *Event = &EventToken;
  Record('E', 0, 0, 0);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockInstall(EFI_HANDLE *Handle, EFI_GUID *Guid,
  EFI_INTERFACE_TYPE Type, VOID *Interface)
{
  CHECK(Handle != NULL && Type == EFI_NATIVE_INTERFACE);
  CHECK(memcmp(Guid, &mOtgGuid, sizeof(*Guid)) == 0);
  Installed = Interface;
  CHECK(Installed != NULL && Installed->Revision == 1);
  CHECK(Installed->Start != NULL && Installed->Stop != NULL);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockCloseEvent(EFI_EVENT Event)
{ CHECK(Event == &EventToken || Event == &TimerToken); return EFI_SUCCESS; }

static EFI_STATUS EFIAPI MockCreateEvent(UINT32 Type, EFI_TPL Tpl,
  EFI_EVENT_NOTIFY Notify, VOID *Context, EFI_EVENT *Event)
{
  CHECK(Type == (EVT_TIMER | EVT_NOTIFY_SIGNAL) && Tpl == TPL_CALLBACK);
  CHECK(Notify != NULL);
  TimerNotify = Notify;
  TimerContext = Context;
  *Event = &TimerToken;
  Record('e', 0, 0, 0);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockSetTimer(EFI_EVENT Event, EFI_TIMER_DELAY Type, UINT64 Time)
{
  CHECK(Event == &TimerToken);
  CHECK((Type == TimerPeriodic && Time == 1000000) || Type == TimerCancel);
  TimerArmed = (BOOLEAN)(Type == TimerPeriodic);
  if (Type == TimerCancel) TimerCancels++;
  Record('t', 0, 0, (UINT32)Type);
  return EFI_SUCCESS;
}

static UINT32 UsbMode(void)
{
  UINT32 Mode;
  memcpy(&Mode, (char *)UsbConfig + 0x8c, sizeof(Mode));
  return Mode;
}

static EFI_STATUS EFIAPI MockHost(VOID *This, UINT32 Core, UINT32 Mode)
{
  CHECK(This == UsbConfig && Core == 0 && (Mode == 1 || Mode == 4));
  memcpy((char *)UsbConfig + 0x8c, &Mode, sizeof(Mode));
  if (Mode == 1) {
    Hosts++;
    Record('H', 0, 0, 0);
    return Is("host-failure") ? EFI_DEVICE_ERROR : EFI_SUCCESS;
  }
  Record('M', 0, 0, Mode);
  return EFI_SUCCESS;
}

static void AdvertiseIntent(UINTN Size)
{
  CHECK(CapturedOpen != NULL && CapturedOpen->NotifyRxIntent != NULL);
  CHECK(RemoteIntentCount < sizeof(RemoteIntents) / sizeof(RemoteIntents[0]));
  RemoteIntents[RemoteIntentCount++] = Size;
  Record('I', 0, 0, (UINT32)Size);
  CapturedOpen->NotifyRxIntent(&ChannelToken, CapturedOpen->Private, Size);
}

static void AdvertiseInitialIntents(void)
{
  unsigned Index;
  UINTN Size = Is("small-intents") ? 24 : (Is("tiny-intents") ? 23 : 4096);
  InitialIntentsAdvertised = TRUE;
  if (Is("no-intent")) return;
  for (Index = 0; Index < 6; Index++) AdvertiseIntent(Size);
}

static EFI_STATUS EFIAPI MockRegister(PISTA_GLINK_LINK_CONFIG *Config,
  VOID *Private, INT32 *Raw)
{
  (void)Private;
  CHECK(Config != NULL && Config->Version == 1 && Config->Notify != NULL);
  CHECK(strcmp(Config->Transport, "SMEM") == 0);
  CHECK(strcmp(Config->Remote, "lpass") == 0);
  Registers++;
  Record('R', 0, 0, 0);
  if (Is("register-error")) { *Raw = -1; return EFI_SUCCESS; }
  Config->Handle = &LinkToken;
  CapturedLink = Config;
  *Raw = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockUnregister(VOID *Handle, INT32 *Raw)
{
  CHECK(Handle == &LinkToken);
  CHECK(!ClosePending || TransportClosed);
  Unregisters++;
  Record('U', 0, 0, 0);
  *Raw = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockPollLink(VOID *Handle, UINT32 *Pending, INT32 *Raw)
{
  PISTA_GLINK_LINK_INFO Info = {"SMEM", "lpass", 0, 0};
  CHECK(Handle == &LinkToken);
  *Pending = 0;
  *Raw = 0;
  if (!Is("link-timeout")) CapturedLink->Notify(&Info, NULL);
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockOpen(PISTA_GLINK_OPEN_CONFIG *Config,
  VOID **Channel, INT32 *Raw)
{
  CHECK(Config != NULL && Config->NotifyRx != NULL && Config->NotifyTxDone != NULL);
  CHECK(Config->NotifyState != NULL && Config->NotifyRxIntent != NULL);
  CHECK(strcmp(Config->Transport, "SMEM") == 0);
  CHECK(strcmp(Config->Remote, "lpass") == 0);
  CHECK(strcmp(Config->Name, "PMIC_RTR_ADSP_APPS") == 0);
  Opens++;
  Record('O', 0, 0, 0);
  if (Is("open-error")) { *Raw = -1; return EFI_SUCCESS; }
  CapturedOpen = Config;
  *Channel = &ChannelToken;
  ClosePending = FALSE;
  TransportClosed = FALSE;
  ConnectedSent = FALSE;
  InitialIntentsAdvertised = FALSE;
  RemoteIntentCount = 0;
  ChannelPolls = 0;
  *Raw = 0;
  return EFI_SUCCESS;
}

static void CheckRetainedPackets(void)
{
  size_t Index;
  if (TransportClosed) return;
  for (Index = 0; Index < SentCount; Index++) {
    SENT_PACKET *P = &Sent[Index];
    if (!P->done)
      CHECK(memcmp(P->data, &P->saved, (size_t)P->size) == 0);
  }
}

static EFI_STATUS EFIAPI MockClose(VOID *Channel, INT32 *Raw)
{
  CHECK(Channel == &ChannelToken);
  if (ClosePending && !TransportClosed) {
    Closes++;
    Record('X', 0, 0, 7);
    *Raw = -7; /* native GLINK rejects a second Close while already closing */
    return EFI_SUCCESS;
  }
  CheckRetainedPackets();
  if (Is("tx-efi-error") || Is("tx-raw-error")) {
    size_t Index;
    for (Index = 0; Index < SentCount; Index++) {
      SENT_PACKET *P = &Sent[Index];
      if (!P->done) {
        P->done = TRUE;
        CapturedOpen->NotifyTxDone(Channel, CapturedOpen->Private,
                                  P->private, P->data, P->size);
      AdvertiseIntent(P->intent_size);
      }
    }
  }
  Closes++;
  ClosePending = TRUE;
  Record('C', 0, 0, 0);
  OpenSnapshot = *CapturedOpen;
  LinkSnapshot = *CapturedLink;
  *Raw = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockIntent(VOID *Channel, CONST VOID *Private,
  UINTN Size, INT32 *Raw)
{
  (void)Private;
  CHECK(Channel == &ChannelToken && Size == 4096);
  Intents++;
  *Raw = Is("intent-error") && Intents == 3 ? -1 : 0;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI MockRxDone(VOID *Channel, CONST VOID *Data,
  BOOLEAN Reuse, INT32 *Raw)
{
  CHECK(Channel == &ChannelToken && Data == RxData && Reuse);
  RxReleases++;
  *Raw = Is("rx-release-error") && !FaultConsumed ? -1 : 0;
  if (*Raw != 0) FaultConsumed = TRUE;
  return EFI_SUCCESS;
}

static UINT32 ReadProperty(UINT32 Property)
{
  if (Property == W_ONLINE) {
    if (Is("external-online")) return 1;
    if (Is("external-race") && Count('T', W_GET, W_ONLINE) >= 2) return 1;
    return 0;
  }
  if (Property == W_VOLTAGE) {
    if (Is("external-voltage")) return 5000000;
    if (!Power) return 0;
    if (Is("voltage-low")) return 4300000;
    if (Is("voltage-high")) return 5600000;
    return 5100000;
  }
  if (Property == W_CID) return Is("cid-zero") ? 0 : 1;
  CHECK(Property <= W_CURRENT);
  return Property == W_VBUS ? (Power ? 1 : 0) : Props[Property];
}

static EFI_STATUS EFIAPI MockTx(VOID *Channel, CONST VOID *PacketPrivate,
  CONST VOID *Data, UINTN Size, UINT32 Flags, INT32 *Raw)
{
  WIRE_REQUEST Req;
  BOOLEAN BadEnable, RemoteError = FALSE;
  BOOLEAN TxError;
  UINTN IntentSize;
  unsigned IntentIndex;
  SENT_PACKET *Packet;
  CHECK(Channel == &ChannelToken && Flags == 0);
  CHECK((Size == sizeof(Req) || Size == 28) && Data != NULL && PacketPrivate != NULL);
  CheckRetainedPackets();
  CHECK(InitialIntentsAdvertised);
  for (IntentIndex = 0; IntentIndex < RemoteIntentCount; IntentIndex++)
    if (RemoteIntents[IntentIndex] >= Size) break;
  CHECK(IntentIndex < RemoteIntentCount); /* native options=0 requires an advertised intent */
  IntentSize = RemoteIntents[IntentIndex];
  memmove(&RemoteIntents[IntentIndex], &RemoteIntents[IntentIndex + 1],
          (RemoteIntentCount - IntentIndex - 1) * sizeof(RemoteIntents[0]));
  RemoteIntentCount--;
  memcpy(&Req, Data, sizeof(Req));
  CHECK(Req.owner == W_OWNER);
  if (Req.opcode == W_SUBSCRIBE) {
    const UINT32 *Words = Data;
    CHECK(Size == 28 && Req.type == 2);
    CHECK(Words[3] == 0 && Words[4] == 0 && Words[5] == 0 && Words[6] == 0);
  } else {
    CHECK(Size == sizeof(Req) && Req.type == W_REQUEST && Req.battery == 0);
    CHECK(Req.opcode == W_GET || Req.opcode == W_SET);
    CHECK(Req.property != 0x3b); /* OEM USB_OTG_CURRENT=0x3b is a different namespace. */
    CHECK(Req.property == W_ONLINE || Req.property == W_VOLTAGE || Req.property == W_AP ||
          Req.property == W_SWITCH || Req.property == W_CID || Req.property == W_TYPEC ||
          Req.property == W_VBUS || Req.property == W_CURRENT);
  }
  Record('T', Req.opcode, Req.property, Req.value);
  CHECK(SentCount < MAX_TX);
  Packet = &Sent[SentCount++];
  *Packet = (SENT_PACKET){.private = PacketPrivate, .data = Data, .saved = Req,
                          .size = Size, .intent_size = IntentSize};
  if (Size == 28) memcpy(&Packet->extra, (const char *)Data + 24, 4);
  BadEnable = (BOOLEAN)(Req.opcode == W_SET && Req.property == W_VBUS && Req.value == 1);
  TxError = (BOOLEAN)(BadEnable && (Is("tx-efi-error") || Is("tx-raw-error")));
  Packet->held = (BOOLEAN)((HoldEnableTx && BadEnable) || TxError);
  CHECK(!AckPending);
  PendingReply = (WIRE_REPLY){W_OWNER, W_REQUEST, Req.opcode, Req.property, 0, 0};
  PendingSize = sizeof(PendingReply);
  ReplySuppressed = FALSE;

  if (Req.opcode == W_SUBSCRIBE) {
    PendingSize = 12;
    if (Is("subscribe-error")) ReplySuppressed = TRUE;
    if (Is("subscribe-bad-owner")) PendingReply.owner ^= 1;
    if (Is("subscribe-bad-opcode")) PendingReply.opcode = W_SET;
    if (Is("subscribe-type2")) PendingReply.type = 2;
  } else if (Req.opcode == W_SET) {
    if (Is("remote-enable-error") && BadEnable) RemoteError = TRUE;
    if (Is("current-failure") && Req.property == W_CURRENT && Req.value == 500)
      RemoteError = TRUE;
    if (Is("restore-failure") && Req.property == W_CURRENT &&
        Req.value == SavedCurrent && !RestoreFailed) {
      RestoreFailed = TRUE;
      RemoteError = TRUE;
    }
    if (Is("off-error") && Req.property == W_VBUS && Req.value == 0 && !FaultConsumed) {
      FaultConsumed = TRUE;
      RemoteError = TRUE;
    }
    if (!RemoteError) {
      if (Req.property == W_VBUS) {
        if (!(Is("stale-off-ack") && Req.value == 0 && !FaultConsumed)) Power = (BOOLEAN)Req.value;
        else FaultConsumed = TRUE;
      } else {
        if (Is("restore-stale-ack") && Req.property == W_CURRENT &&
            Req.value == SavedCurrent && !RestoreFailed) RestoreFailed = TRUE;
        else Props[Req.property] = Req.value;
      }
    }
    PendingReply.value = Req.value;
  } else {
    PendingReply.value = ReadProperty(Req.property);
  }
  PendingReply.error = RemoteError ? 1 : 0;
  if (Req.opcode == W_GET && Req.property == W_CURRENT && Is("snapshot-get-error"))
    PendingReply.error = 1;
  if (Req.opcode == W_GET && Req.property == W_VOLTAGE && Power &&
      Is("detach-during-start")) DetachPending = TRUE;

  if (BadEnable) {
    if (TxError) ReplySuppressed = TRUE;
    if (Is("lost-enable-ack") || Is("held-enable-buffer")) ReplySuppressed = TRUE;
    if (Is("bad-owner")) PendingReply.owner ^= 1;
    if (Is("bad-type")) PendingReply.type = 2;
    if (Is("bad-opcode")) PendingReply.opcode = W_GET;
    if (Is("bad-property")) PendingReply.property = W_SWITCH;
    if (Is("short-header")) PendingSize = 8;
    if (Is("short-property")) PendingSize = 12;
    if (Is("short-reply")) PendingSize = 20;
    if (Is("oversize-reply")) PendingSize = sizeof(PendingReply) + 4;
  }
  if (Req.opcode == W_SET && Req.property == W_SWITCH && Req.value == 1 && !RemoteError)
    SourcePending = TRUE;
  AckPending = !ReplySuppressed;
  Polls = 0;
  if (Is("timer-reentrant") && TimerNotify != NULL && !TimerReentered) {
    size_t Before = EventCount;
    TimerReentered = TRUE;
    TimerNotify(&TimerToken, TimerContext);
    CHECK(EventCount == Before); /* an operation's expected ACK must not be overwritten */
  }
  *Raw = Is("tx-raw-error") && TxError ? -1 : 0;
  return Is("tx-efi-error") && TxError ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static void DeliverSource(UINT32 Notification)
{
  UINT32 Message[4] = {W_OWNER, 2, W_NOTIFY, Notification};
  UINTN Size = sizeof(Message);
  if (Notification == 0x50) {
    if (Is("no-source")) return;
    if (Is("source-bad-owner")) Message[0] ^= 1;
    if (Is("source-bad-type")) Message[1] = 1;
    if (Is("source-bad-opcode")) Message[2] ^= 1;
    if (Is("source-short")) Size = 12;
    if (Is("source-unknown")) Message[3] = 0x52;
  }
  Record('N', Message[2], 0, Message[3]);
  RxData = Message;
  CapturedOpen->NotifyRx(&ChannelToken, CapturedOpen->Private, NULL, Message, Size, 4096);
}

static EFI_STATUS EFIAPI MockPollChannel(VOID *Channel, INT32 *Raw)
{
  size_t Index;
  CHECK(Channel == &ChannelToken);
  ChannelPolls++;
  *Raw = 0;
  CheckRetainedPackets();
  if (ClosePending) {
    CHECK(memcmp(CapturedOpen, &OpenSnapshot, sizeof(OpenSnapshot)) == 0);
    CHECK(memcmp(CapturedLink, &LinkSnapshot, sizeof(LinkSnapshot)) == 0);
    if (!HoldClose) {
      TransportClosed = TRUE;
      ClosePending = FALSE;
      CapturedOpen->NotifyState(Channel, CapturedOpen->Private, 1);
      Record('c', 0, 0, 0);
    }
    return EFI_SUCCESS;
  }
  if (!ConnectedSent) {
    if (!Is("connect-timeout")) {
      ConnectedSent = TRUE;
      CapturedOpen->NotifyState(Channel, CapturedOpen->Private, 0);
      if (!Is("delayed-intent")) AdvertiseInitialIntents();
    }
    return EFI_SUCCESS;
  }
  if (!InitialIntentsAdvertised && Is("delayed-intent") && ChannelPolls >= 5)
    AdvertiseInitialIntents();
  for (Index = 0; Index < SentCount; Index++) {
    SENT_PACKET *P = &Sent[Index];
    if (!P->done && !P->held) {
      P->done = TRUE;
      CapturedOpen->NotifyTxDone(Channel, CapturedOpen->Private,
                                P->private, P->data, P->size);
      AdvertiseIntent(P->intent_size);
    }
  }
  if (DetachPending) {
    DetachPending = FALSE;
    DeliverSource(0x51);
    return EFI_SUCCESS;
  }
  if (SourcePending && !AckPending) {
    SourcePending = FALSE;
    DeliverSource(0x50);
    return EFI_SUCCESS;
  }
  if (AckPending && ++Polls >= 2) {
    /* Back oversized replies with real accessible bytes; ASan catches overreads. */
    struct { WIRE_REPLY reply; UINT32 extra; } Buffer = {PendingReply, 0xbad};
    AckPending = FALSE;
    Record('A', PendingReply.opcode, PendingReply.property, PendingReply.value);
    /* RxDone must receive exactly the original transport data pointer. */
    RxData = PendingSize > sizeof(PendingReply) ? (VOID *)&Buffer : (VOID *)&PendingReply;
    CapturedOpen->NotifyRx(Channel, CapturedOpen->Private, NULL, RxData, PendingSize, 4096);
  }
  return EFI_SUCCESS;
}

static void Init(void)
{
  EFI_STATUS Result;
  CHECK(EFI_ERROR(EFI_DEVICE_ERROR) && !EFI_ERROR(EFI_SUCCESS));
  Props[W_AP] = SavedAp;
  Props[W_TYPEC] = SavedTypec;
  Props[W_SWITCH] = SavedSwitch;
  Props[W_CURRENT] = SavedCurrent;
  Power = Is("foreign-boost");
  HoldClose = Is("async-close") || Is("late-close-poll");
  HoldEnableTx = Is("held-enable-buffer") || Is("async-close");
  UsbConfig[0] = 0x20001;
  UsbConfig[0x50 / 8] = (UINT64)(UINTN)MockHost;
  { UINT32 Mode = 4; memcpy((char *)UsbConfig + 0x8c, &Mode, sizeof(Mode)); }
  BootServices.LocateProtocol = MockLocate;
  BootServices.Stall = MockStall;
  BootServices.CreateEventEx = MockCreateEventEx;
  BootServices.CreateEvent = MockCreateEvent;
  BootServices.SetTimer = MockSetTimer;
  BootServices.InstallProtocolInterface = MockInstall;
  BootServices.CloseEvent = MockCloseEvent;
  BootServices.LoadImage = UnexpectedLoadImage;
  Glink.Revision = 0x10001;
  Glink.RegisterLink = MockRegister;
  Glink.UnregisterLink = MockUnregister;
  Glink.Open = MockOpen;
  Glink.Close = MockClose;
  Glink.Tx = MockTx;
  Glink.QueueRxIntent = MockIntent;
  Glink.RxDone = MockRxDone;
  Glink.PollLink = MockPollLink;
  Glink.PollChannel = MockPollChannel;
  Result = PistaUsbOtgEntry(gImageHandle, NULL);
  STATUS(Result, EFI_SUCCESS);
  CHECK(Installed != NULL && EbsNotify != NULL && TimerNotify != NULL);
  CHECK(Registers == 0 && Opens == 0 && Writes() == 0); /* entry must be inert */
}

static void AssertRestored(void)
{
  CHECK(!Power);
  CHECK(Props[W_AP] == SavedAp && Props[W_TYPEC] == SavedTypec);
  CHECK(Props[W_SWITCH] == SavedSwitch && Props[W_CURRENT] == SavedCurrent);
  CHECK(Unregisters == Registers);
  CHECK(LoadImages == 0);
  CHECK(UsbMode() == (Is("ebs") ? 1U : 4U));
}

static void AssertOffSequence(size_t Begin)
{
  size_t Off = FindAfter(Begin, 'T', W_SET, W_VBUS, 0);
  size_t Ack = FindAfter(Off + 1, 'A', W_SET, W_VBUS, 0);
  size_t Get = FindAfter(Ack + 1, 'T', W_GET, W_VBUS, 0);
  (void)FindAfter(Get + 1, 'A', W_GET, W_VBUS, 0);
}

static size_t AssertRestoreProperty(size_t Begin, UINT32 Property, UINT32 Value)
{
  size_t Set = FindAfter(Begin, 'T', W_SET, Property, Value);
  size_t Ack = FindAfter(Set + 1, 'A', W_SET, Property, Value);
  size_t Get = FindAfter(Ack + 1, 'T', W_GET, Property, 0);
  return FindAfter(Get + 1, 'A', W_GET, Property, Value);
}

static void AssertRestoreOrder(size_t Begin, BOOLEAN IncludeTypec)
{
  size_t Pos = AssertRestoreProperty(Begin, W_CURRENT, SavedCurrent);
  Pos = AssertRestoreProperty(Pos + 1, W_SWITCH, SavedSwitch);
  if (IncludeTypec) Pos = AssertRestoreProperty(Pos + 1, W_TYPEC, SavedTypec);
  Pos = AssertRestoreProperty(Pos + 1, W_AP, SavedAp);
  (void)FindAfter(Pos + 1, 'C', 0, 0, 0);
}

static void AssertStartOrder(void)
{
  size_t Subscribe = FindAfter(0, 'T', W_SUBSCRIBE, 0, 0);
  size_t Switch = FindAfter(Subscribe + 1, 'T', W_SET, W_SWITCH, 1);
  size_t Source = FindAfter(Switch + 1, 'N', W_NOTIFY, 0, 0x50);
  size_t Limit = FindAfter(Source + 1, 'T', W_SET, W_CURRENT, 500);
  size_t Enable = FindAfter(Limit + 1, 'T', W_SET, W_VBUS, 1);
  size_t Ack = FindAfter(Enable + 1, 'A', W_SET, W_VBUS, 1);
  size_t Voltage = FindAfter(Ack + 1, 'T', W_GET, W_VOLTAGE, 0);
  size_t Measured = FindAfter(Voltage + 1, 'A', W_GET, W_VOLTAGE, 5100000);
  (void)FindAfter(Measured + 1, 'H', 0, 0, 0);
  CHECK(Count('T', W_SET, W_CURRENT) >= 1);
  CHECK(Count('T', W_SET, 0x3b) == 0);
  CHECK(Intents == 6 && LoadImages == 0);
}

static void CaseSuccess(void)
{
  size_t Begin, BeforeSecondStop;
  STATUS(Installed->Start(), EFI_SUCCESS);
  CHECK(Hosts == 1 && Power);
  AssertStartOrder();
  STATUS(Installed->Start(), EFI_ALREADY_STARTED);
  CHECK(Hosts == 1 && Opens == 1);
  Begin = EventCount;
  STATUS(Installed->Stop(), EFI_SUCCESS);
  AssertOffSequence(Begin);
  AssertRestoreOrder(Begin, !Is("cid-zero"));
  AssertRestored();
  BeforeSecondStop = EventCount;
  STATUS(Installed->Stop(), EFI_SUCCESS);
  CHECK(EventCount == BeforeSecondStop);
  if (Is("cid-zero")) CHECK(Count('T', W_SET, W_TYPEC) == 0);
  if (Is("timer-reentrant")) CHECK(TimerReentered);
  if (Is("delayed-intent")) {
    size_t Advertised = FindAfter(0, 'I', 0, 0, 4096);
    size_t FirstTx = FindAfter(Advertised + 1, 'T', W_GET, W_ONLINE, 0);
    CHECK(Advertised < FirstTx && ChannelPolls >= 5);
  }
}

static void CaseExternal(void)
{
  STATUS(Installed->Start(), EFI_ACCESS_DENIED);
  CHECK(Hosts == 0 && Writes() == 0);
  CHECK(Closes == 1 && Unregisters == 1);
  if (Is("foreign-boost")) CHECK(Power); /* never disable somebody else's boost */
  else AssertRestored();
}

static void CaseStartFailure(void)
{
  EFI_STATUS Expected = EFI_DEVICE_ERROR;
  BOOLEAN Enabled = TRUE;
  if (Is("lost-enable-ack") || Is("held-enable-buffer") || Is("bad-owner") ||
      Is("bad-type") || Is("bad-opcode") || Is("bad-property") || Is("short-header"))
    Expected = EFI_TIMEOUT;
  if (Is("short-property") || Is("short-reply") || Is("oversize-reply"))
    Expected = EFI_PROTOCOL_ERROR;
  if (Is("external-race")) Expected = EFI_ACCESS_DENIED;
  if (Is("detach-during-start")) Expected = EFI_NOT_READY;
  if (Is("current-failure") || Is("external-race") || Is("rx-release-error")) Enabled = FALSE;
  STATUS(Installed->Start(), Expected);
  CHECK(Hosts == (Is("host-failure") ? 1U : 0U));
  if (Enabled) AssertOffSequence(0);
  else CHECK(Count('T', W_SET, W_VBUS) == 0);
  AssertRestored();
  CHECK(Closes == 1);
  if (!Is("rx-release-error")) AssertRestoreOrder(0, TRUE);
  if (Is("held-enable-buffer")) CHECK(SentCount > 8); /* one retained packet survived reuse */
  if (Is("tx-efi-error") || Is("tx-raw-error"))
    CHECK(Count('T', W_SET, W_VBUS) == 2); /* enable once, then cleanup OFF, never retry a held buffer */
}

static void CaseEbs(void)
{
  size_t Begin;
  STATUS(Installed->Start(), EFI_SUCCESS);
  Begin = EventCount;
  EbsNotify(&EventToken, EbsContext);
  CHECK(!TimerArmed && TimerCancels == 1);
  (void)FindAfter(Begin, 't', 0, 0, TimerCancel);
  AssertOffSequence(Begin);
  AssertRestoreOrder(Begin, TRUE);
  AssertRestored();
}

static void CaseEbsReturn(void)
{
  size_t Begin;
  STATUS(Installed->Start(), EFI_SUCCESS);
  CHECK(TimerArmed && Power && UsbMode() == 1 && Hosts == 1);
  Begin = EventCount;
  EbsNotify(&EventToken, EbsContext);
  CHECK(!TimerArmed && TimerCancels == 1 && !Power);
  (void)FindAfter(Begin, 't', 0, 0, TimerCancel);
  AssertOffSequence(Begin);
  AssertRestoreOrder(Begin, TRUE);
  CHECK(UsbMode() == 1); /* EBS preserves host for the OS handoff. */
  CHECK(Unregisters == Registers);

  /* If EBS/StartImage returns, ordinary menu cleanup must restore device role. */
  Begin = EventCount;
  STATUS(Installed->Stop(), EFI_SUCCESS);
  (void)FindAfter(Begin, 'M', 0, 0, 4);
  CHECK(!TimerArmed);
  AssertRestored();

  /* A second Start in this session must refuse: Mu emits BeforeEBS only once. */
  Begin = EventCount;
  STATUS(Installed->Start(), EFI_ABORTED);
  CHECK(EventCount == Begin && Hosts == 1 && !Power);
  CHECK(Registers == 1 && Opens == 1 && Closes == 1);
}

static void CaseAsyncClose(void)
{
  size_t BeforeRestart, Index;
  unsigned RegisterCount, OpenCount;
  STATUS(Installed->Start(), EFI_SUCCESS);
  STATUS(Installed->Stop(), EFI_TIMEOUT);
  CHECK(!Power && Unregisters == 0 && ClosePending);
  CHECK(memcmp(CapturedOpen, &OpenSnapshot, sizeof(OpenSnapshot)) == 0);
  CHECK(memcmp(CapturedLink, &LinkSnapshot, sizeof(LinkSnapshot)) == 0);
  CheckRetainedPackets();
  BeforeRestart = EventCount;
  RegisterCount = Registers;
  OpenCount = Opens;
  STATUS(Installed->Start(), EFI_TIMEOUT);
  CHECK(Registers == RegisterCount && Opens == OpenCount);
  CHECK(Writes() > 0 && Count('T', W_SET, W_VBUS) == 2);
  CHECK(EventCount == BeforeRestart && Unregisters == 0 && Closes == 1);
  CheckRetainedPackets();
  /* A late completion is allowed after Stop returned: callback/data stay alive. */
  for (Index = 0; Index < SentCount; Index++) {
    SENT_PACKET *P = &Sent[Index];
    if (!P->done) {
      P->done = TRUE;
      CapturedOpen->NotifyTxDone(&ChannelToken, CapturedOpen->Private,
                                P->private, P->data, P->size);
      AdvertiseIntent(P->intent_size);
    }
  }
  TransportClosed = TRUE;
  ClosePending = FALSE;
  CapturedOpen->NotifyState(&ChannelToken, CapturedOpen->Private, 1);
  STATUS(Installed->Stop(), EFI_SUCCESS);
  CHECK(Unregisters == 1);
  HoldClose = FALSE;
  HoldEnableTx = FALSE;
  STATUS(Installed->Start(), EFI_SUCCESS);
  CHECK(Registers == RegisterCount + 1 && Opens == OpenCount + 1);
  STATUS(Installed->Stop(), EFI_SUCCESS);
  AssertRestored();
}

static void CaseLateClosePoll(void)
{
  size_t Begin;
  STATUS(Installed->Start(), EFI_SUCCESS);
  STATUS(Installed->Stop(), EFI_TIMEOUT);
  CHECK(!Power && ClosePending && !TransportClosed);
  CHECK(Closes == 1 && Unregisters == 0);
  CheckRetainedPackets();
  Begin = EventCount;
  HoldClose = FALSE; /* let the next real PollChannel deliver the delayed ACK */
  STATUS(Installed->Stop(), EFI_SUCCESS);
  CHECK(Closes == 1 && Unregisters == 1 && TransportClosed);
  (void)FindAfter(Begin, 'c', 0, 0, 0);
  AssertRestored();
}

static void CaseUnconfirmedOff(void)
{
  size_t Begin;
  STATUS(Installed->Start(), EFI_SUCCESS);
  Begin = EventCount;
  STATUS(Installed->Stop(), EFI_DEVICE_ERROR);
  CHECK(Power && Closes == 0 && Unregisters == 0);
  if (Is("stale-off-ack")) {
    /* A well-formed but stale SET ACK is not evidence that power went away. */
    size_t Off = FindAfter(Begin, 'T', W_SET, W_VBUS, 0);
    size_t Get = FindAfter(Off + 1, 'T', W_GET, W_VBUS, 0);
    (void)FindAfter(Get + 1, 'A', W_GET, W_VBUS, 1);
  }
  STATUS(Installed->Stop(), EFI_SUCCESS);
  AssertRestored();
}

static void CaseRestoreFailure(void)
{
  size_t Begin;
  STATUS(Installed->Start(), EFI_SUCCESS);
  STATUS(Installed->Stop(), EFI_DEVICE_ERROR);
  CHECK(!Power && Closes == 0 && Unregisters == 0);
  CHECK(Props[W_CURRENT] == 500);
  CHECK(Props[W_AP] == SavedAp && Props[W_TYPEC] == SavedTypec && Props[W_SWITCH] == SavedSwitch);
  Begin = EventCount;
  STATUS(Installed->Stop(), EFI_SUCCESS);
  CHECK(Count('T', W_SET, W_CURRENT) == 3);
  CHECK(Count('T', W_SET, W_AP) == 2);
  (void)FindAfter(Begin, 'T', W_SET, W_CURRENT, SavedCurrent);
  AssertRestored();
}

static void CaseSourceFailure(void)
{
  size_t Restore;
  STATUS(Installed->Start(), EFI_NOT_READY);
  CHECK(Hosts == 0 && !Power && Count('T', W_SET, W_VBUS) == 0);
  CHECK(Count('T', W_SET, W_CURRENT) == 0);
  Restore = AssertRestoreProperty(0, W_SWITCH, SavedSwitch);
  Restore = AssertRestoreProperty(Restore + 1, W_TYPEC, SavedTypec);
  (void)AssertRestoreProperty(Restore + 1, W_AP, SavedAp);
  AssertRestored();
}

static void CasePreflightFailure(void)
{
  STATUS(Installed->Start(), Is("snapshot-get-error") ? EFI_DEVICE_ERROR : EFI_TIMEOUT);
  CHECK(Hosts == 0 && Writes() == 0);
  AssertRestored();
}

static void CaseDetach(void)
{
  size_t Begin, After;
  STATUS(Installed->Start(), EFI_SUCCESS);
  CHECK(Power && Hosts == 1);
  Begin = EventCount;
  DetachPending = TRUE;
  TimerNotify(&TimerToken, TimerContext);
  (void)FindAfter(Begin, 'N', W_NOTIFY, 0, 0x51);
  AssertOffSequence(Begin);
  AssertRestoreOrder(Begin, TRUE);
  AssertRestored();
  After = EventCount;
  TimerNotify(&TimerToken, TimerContext);
  CHECK(EventCount == After); /* inactive timer cannot reopen or alter state */
}

static void CaseReadinessFailure(void)
{
  STATUS(Installed->Start(), EFI_TIMEOUT);
  CHECK(Hosts == 0 && Writes() == 0 && !Power);
  if (Is("small-intents")) {
    CHECK(SentCount == 7); /* 24-byte preflight GETs work; 28-byte subscribe cannot Tx. */
    CHECK(Count('T', W_SUBSCRIBE, 0) == 0);
  } else CHECK(SentCount == 0); /* connected without a usable advertisement is not TX-ready */
  CHECK(Closes == 1);
  AssertRestored();
}

static void CaseOpenFailure(void)
{
  EFI_STATUS Expected = (Is("link-timeout") || Is("connect-timeout")) ? EFI_TIMEOUT : EFI_DEVICE_ERROR;
  STATUS(Installed->Start(), Expected);
  CHECK(Hosts == 0 && Writes() == 0);
  CHECK(Unregisters == (Is("register-error") ? 0U : 1U));
  if (Is("register-error") || Is("link-timeout") || Is("open-error")) CHECK(Closes == 0);
  else CHECK(Closes == 1);
  CHECK(LoadImages == 0);
}

int main(int Argc, char **Argv)
{
  size_t Index;
  unsigned Received = 0;
  CHECK(Argc == 2);
  Case = Argv[1];
  Init();
  if (Is("success") || Is("cid-zero") || Is("subscribe-type2") ||
      Is("timer-reentrant") || Is("delayed-intent")) CaseSuccess();
  else if (Is("external-online") || Is("external-voltage") || Is("foreign-boost")) CaseExternal();
  else if (Is("ebs")) CaseEbs();
  else if (Is("ebs-return")) CaseEbsReturn();
  else if (Is("async-close")) CaseAsyncClose();
  else if (Is("late-close-poll")) CaseLateClosePoll();
  else if (Is("off-error") || Is("stale-off-ack")) CaseUnconfirmedOff();
  else if (Is("restore-failure") || Is("restore-stale-ack")) CaseRestoreFailure();
  else if (Is("detach")) CaseDetach();
  else if (Is("no-intent") || Is("small-intents") || Is("tiny-intents")) CaseReadinessFailure();
  else if (Is("no-source") || Is("source-bad-owner") || Is("source-bad-type") ||
           Is("source-bad-opcode") || Is("source-short") || Is("source-unknown")) CaseSourceFailure();
  else if (Is("subscribe-error") || Is("subscribe-bad-owner") ||
           Is("subscribe-bad-opcode") || Is("snapshot-get-error")) CasePreflightFailure();
  else if (Is("register-error") || Is("link-timeout") || Is("open-error") ||
           Is("connect-timeout") || Is("intent-error")) CaseOpenFailure();
  else CaseStartFailure();
  for (Index = 0; Index < EventCount; Index++)
    if (Events[Index].kind == 'A' || Events[Index].kind == 'N') Received++;
  CHECK(RxReleases == Received); /* every ACK/notification buffer is returned, including malformed frames */
  printf("PASS %s: %zu GLINK requests, %u host start(s), %u close(s), %u RX releases\n",
         Case, SentCount, Hosts, Closes, RxReleases);
  return 0;
}
