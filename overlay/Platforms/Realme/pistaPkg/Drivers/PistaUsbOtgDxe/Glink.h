/** @file
  Minimal ABI of the bundled SM8750 GlinkDxe (revision 0x10001).
  Recovered from GlinkDxe and its PmicGlinkDxe consumer; see docs/re/04 and 05.
  All methods omit This, return EFI_STATUS, and also return a signed GLINK
  status through the last argument. Both results must indicate success.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#ifndef PISTA_GLINK_H_
#define PISTA_GLINK_H_
#include <Uefi.h>

#define PISTA_GLINK_PROTOCOL_GUID \
  { 0x3BFCF64D, 0x00CD, 0x41CB, { 0xBE, 0xA5, 0xA7, 0x6C, 0x3A, 0x24, 0x3D, 0xED } }
#define PISTA_GLINK_DRIVER_GUID \
  { 0x7942A7EB, 0xB7D5, 0x4E2E, { 0xB9, 0x08, 0x83, 0x1E, 0x4D, 0xE5, 0x5B, 0x58 } }

typedef struct {
  CONST CHAR8  *Transport;
  CONST CHAR8  *Remote;
  UINT32       State;
  UINT32       Reserved;
} PISTA_GLINK_LINK_INFO;

typedef struct {
  UINT32       Version;
  UINT32       Reserved;
  CONST CHAR8  *Transport;
  CONST CHAR8  *Remote;
  VOID (EFIAPI *Notify)(CONST PISTA_GLINK_LINK_INFO *, VOID *);
  VOID         *Handle;
} PISTA_GLINK_LINK_CONFIG;

typedef struct {
  CONST CHAR8  *Transport;      // 0x00
  CONST CHAR8  *Remote;         // 0x08
  CONST CHAR8  *Name;           // 0x10
  UINT32       Options;        // 0x18
  UINT32       Reserved;
  VOID         *Private;       // 0x20
  VOID (EFIAPI *NotifyRx)(VOID *, CONST VOID *, CONST VOID *, CONST VOID *, UINTN, UINTN); // 0x28
  VOID         *NotifyRxTracer;
  VOID         *NotifyRxVector;
  VOID (EFIAPI *NotifyTxDone)(VOID *, CONST VOID *, CONST VOID *, CONST VOID *, UINTN); // 0x40
  VOID (EFIAPI *NotifyState)(VOID *, CONST VOID *, UINT32); // 0x48
  VOID         *NotifyRxIntentRequest; // 0x50; unused
  VOID (EFIAPI *NotifyRxIntent)(VOID *, CONST VOID *, UINTN); // 0x58
  VOID         *Unused[6];      // 0x60..0x88
} PISTA_GLINK_OPEN_CONFIG;

typedef struct {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *RegisterLink)(PISTA_GLINK_LINK_CONFIG *, VOID *, INT32 *);
  EFI_STATUS (EFIAPI *UnregisterLink)(VOID *, INT32 *);
  EFI_STATUS (EFIAPI *Open)(PISTA_GLINK_OPEN_CONFIG *, VOID **, INT32 *);
  EFI_STATUS (EFIAPI *Close)(VOID *, INT32 *);
  EFI_STATUS (EFIAPI *Tx)(VOID *, CONST VOID *, CONST VOID *, UINTN, UINT32, INT32 *);
  VOID *TxVector;
  EFI_STATUS (EFIAPI *QueueRxIntent)(VOID *, CONST VOID *, UINTN, INT32 *);
  EFI_STATUS (EFIAPI *RxDone)(VOID *, CONST VOID *, BOOLEAN, INT32 *);
  VOID *Unused[6];              // 0x48..0x70
  EFI_STATUS (EFIAPI *PollLink)(VOID *, UINT32 *, INT32 *);
  EFI_STATUS (EFIAPI *PollChannel)(VOID *, INT32 *);
} PISTA_GLINK_PROTOCOL;

STATIC_ASSERT (sizeof (PISTA_GLINK_LINK_CONFIG) == 0x28, "GLINK link config ABI");
STATIC_ASSERT (sizeof (PISTA_GLINK_OPEN_CONFIG) == 0x90, "GLINK open config ABI");
STATIC_ASSERT (OFFSET_OF (PISTA_GLINK_PROTOCOL, Tx) == 0x28, "GLINK Tx ABI");
STATIC_ASSERT (OFFSET_OF (PISTA_GLINK_PROTOCOL, PollChannel) == 0x80, "GLINK poll ABI");
#endif
