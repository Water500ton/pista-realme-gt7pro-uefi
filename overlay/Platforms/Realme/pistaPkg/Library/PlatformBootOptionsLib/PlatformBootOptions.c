#include <Library/DebugLib.h>
#include <Library/PlatformBootOptionsLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>

// 与 pistaPkg/Application/AndroidBoot/AndroidBoot.inf 的 FILE_GUID 一致
STATIC EFI_GUID mAndroidBootGuid = {
  0x8A7E5C21, 0x3D4F, 0x49B6, { 0xA1, 0xE2, 0x9F, 0x0C, 0x6B, 0x4D, 0x8E, 0x10 }
};

// 与 pistaPkg/Application/EspLinuxBoot/EspLinuxBoot.inf 的 FILE_GUID 一致
STATIC EFI_GUID mEspLinuxBootGuid = {
  0x4C9E2A11, 0x8B5D, 0x4F73, { 0x9E, 0x21, 0x6A, 0x3C, 0x8D, 0x1B, 0x5F, 0x40 }
};

// 与 pistaPkg/Application/PistaAcpi/PistaAcpi.inf 的 FILE_GUID 一致
STATIC EFI_GUID mPistaAcpiGuid = {
  0x7B2E4A61, 0x9C3D, 0x4F82, { 0xA1, 0xE7, 0x5D, 0x6C, 0x8B, 0x9F, 0x20, 0x43 }
};

VOID
GetPlatformBootOptions (
  OUT EFI_PLATFORM_BOOT_OPTION **BootOption,
  OUT UINT8                     *BootOptionCount)
{
  EFI_PLATFORM_BOOT_OPTION *LocalBootOption      = NULL;
  UINT8                     LocalBootOptionCount = 0;

  // 注：UEFI Shell 由 PlatformBootManager.c 带 L"-nostartup -nomap" 参数注册（兜底 + 菜单可选）
  LocalBootOption = AllocateZeroPool (4 * sizeof (EFI_PLATFORM_BOOT_OPTION));
  if (LocalBootOption == NULL) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Allocate Memory for Boot Options!\n", __FUNCTION__));
    goto exit;
  }

  // 1. 内置安卓引导（默认自动启动：倒计时结束不按音量+直接进安卓，按音量+进 UEFI 引导菜单）
  LocalBootOption[0].AppName       = L"Android";
  LocalBootOption[0].AppGuid       = &mAndroidBootGuid;
  LocalBootOption[0].LoadAttribute = LOAD_OPTION_ACTIVE;

  // 2. 内置 ESP Linux 启动项（菜单手动选择，避免干扰日常自动进安卓）
  LocalBootOption[1].AppName       = L"ESP Linux (/boot/Image.efi)";
  LocalBootOption[1].AppGuid       = &mEspLinuxBootGuid;
  LocalBootOption[1].LoadAttribute = 0;

  // 3. 内置 USB Mass Storage（菜单手动选择）
  LocalBootOption[2].AppName       = L"Mass Storage";
  LocalBootOption[2].AppGuid       = FixedPcdGetPtr (PcdMassStorageFile);
  LocalBootOption[2].LoadAttribute = 0;

  // 4. Windows（ACPI 表 + \EFI\Microsoft\Boot\bootmgfw.efi，菜单手动选择）
  //    只有走这个入口才会安装 ACPI；Android / ESP Linux 继续用设备树。
  LocalBootOption[3].AppName       = L"Windows (ACPI)";
  LocalBootOption[3].AppGuid       = &mPistaAcpiGuid;
  LocalBootOption[3].LoadAttribute = 0;

  LocalBootOptionCount = 4;

exit:
  *BootOption      = LocalBootOption;
  *BootOptionCount = LocalBootOptionCount;
}
