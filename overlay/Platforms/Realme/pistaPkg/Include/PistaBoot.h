/**
  PistaBoot.h - 内嵌内核负载（FV.PISTA_PAYLOAD）的公共定义

  布局（见 pista.fdf）:

    FD (0xA7100000, FD_SIZE)
    +----------------------------+ 0x000000
    | FVMAIN_COMPACT             |  0x300000  运行中的固件（SEC + LZMA FVMAIN）
    +----------------------------+ 0x300000  <- PcdFvBaseAddress + PcdFvSize
    | FV.PISTA_PAYLOAD           |  PAYLOAD_FV_SIZE  内核 / DTB 原始负载
    +----------------------------+ FD_SIZE

  FV.PISTA_PAYLOAD 不在 PEI 的 FV HOB 里，需要 LinuxLoaderApp 用
  gDS->ProcessFirmwareVolume() 注册后，再通过 FirmwareVolume2Protocol 读取。

  这里的 GUID 必须与 pista.fdf / LinuxLoaderApp.inf / AutoBootLinuxDxe.inf
  中的字面值保持一致；tools/verify_overlay.py 会做交叉校验。
**/

#pragma once

#include <Uefi.h>

/* FV.PISTA_PAYLOAD 的 FvNameGuid */
#define PISTA_PAYLOAD_FV_NAME_GUID \
  { 0x6A1F0C3E, 0x9D5B, 0x4A77, { 0x8E, 0x42, 0x1C, 0x9B, 0x7D, 0x0A, 0x5F, 0x31 } }

/* 内核 Image（arm64 EFI stub，PE32 段） */
#define PISTA_KERNEL_FILE_GUID \
  { 0x8F3E2B14, 0x6C7A, 0x4D90, { 0xB1, 0xE5, 0x3A, 0x5C, 0x8D, 0x2F, 0x7E, 0x64 } }

/* 设备树 blob（RAW 段） */
#define PISTA_DTB_FILE_GUID \
  { 0xD4C7A921, 0x5B3E, 0x4F88, { 0xA6, 0xD0, 0x2E, 0x9F, 0x1B, 0x4C, 0x8A, 0x73 } }

/* LinuxLoaderApp 自身的 FILE_GUID（AutoBootLinuxDxe 用它找应用） */
#define PISTA_LOADER_APP_FILE_GUID \
  { 0x5B2A2E11, 0x8E4B, 0x4C0F, { 0x9A, 0x2F, 0x0D, 0x6B, 0x7F, 0x3C, 0x1A, 0x55 } }

/* arm64 Image 头 */
#define PISTA_ARM64_IMAGE_MAGIC   0x644D5241U   /* "ARM\x64" @ 0x38 */
#define PISTA_ARM64_TEXT_OFFSET   0x08
#define PISTA_ARM64_IMAGE_SIZE    0x10

/* FDT */
#define PISTA_FDT_MAGIC           0xD00DFEEDU

/* 负载上限（与 fdf 中 PAYLOAD_FV_SIZE 对应，仅用于早期越界检查） */
#define PISTA_KERNEL_MAX_SIZE     0x03000000U   /* 48 MB */
#define PISTA_DTB_MAX_SIZE        0x00400000U   /* 4 MB */

/* 引导命令行上限（LoadOptions，ASCII） */
#define PISTA_CMDLINE_MAX         256
