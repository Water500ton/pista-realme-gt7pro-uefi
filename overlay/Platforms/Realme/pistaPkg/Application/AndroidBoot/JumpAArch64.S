#include <AArch64/AArch64.h>
#include <AsmMacroLib.h>

.set CTRL_M_BIT, (1 << 0)
.set CTRL_C_BIT, (1 << 2)
.set CTRL_I_BIT, (1 << 12)

//
// VOID
// EFIAPI
// PistaJumpToLinux (
//   IN UINT64  KernelEntry,
//   IN UINT64  FdtAddr
//   );
//
// 调用前必须已 ExitBootServices() 并刷净数据缓存 (WriteBackInvalidateDataCache)。
// 关闭 MMU/D-Cache 后绝不访问栈，参数全程留在 x19/x20。
//
ASM_FUNC(PistaJumpToLinux)
  mov     x19, x0
  mov     x20, x1

  // 屏蔽全部中断 (DAIF)
  msr     daifset, #0xf
  isb

  // 关闭当前 EL (EL1 或 EL2) 的 MMU / D-Cache / I-Cache 并刷新 TLB
  EL1_OR_EL2(x2)
1:
  mrs     x3, sctlr_el1
  mov     x4, #~(CTRL_M_BIT | CTRL_C_BIT | CTRL_I_BIT)
  and     x3, x3, x4
  msr     sctlr_el1, x3
  tlbi    vmalle1
  b       3f
2:
  mrs     x3, sctlr_el2
  mov     x4, #~(CTRL_M_BIT | CTRL_C_BIT | CTRL_I_BIT)
  and     x3, x3, x4
  msr     sctlr_el2, x3
  tlbi    alle2
3:
  ic      iallu
  dsb     sy
  isb

  // 标准 ARM64 Linux 启动协议: x0 = FDT 物理地址, x1..x3 = 0
  mov     x0, x20
  mov     x1, xzr
  mov     x2, xzr
  mov     x3, xzr
  br      x19
