_Head:
  adr   x1, _Payload    /* Set _Payload address */
  b     _Start          /* Jump to the real code */

#if REQUIRES_KERNEL_HEADER == 1
_StackBase:
  /* Text Offset = 0：pista 的 ABL 对 text_offset=FD_BASE 会拒绝大镜像或覆盖数据，
   * 实测 text_offset=0 + 裸 arm64 Image (kernel_compression="none") 稳定交接。
   */
  .quad 0               /* Text Offset */

_StackSize:
  /* 默认等于 FD_SIZE (3 MB)；当 tools/pack_android_uefi.py 追加内嵌安卓内核时，
   * 会把此字段更新为 [BootShim + 3 MB FD + 内嵌内核载荷] 的总大小，确保 ABL 预留足够内存。
   */
  .quad FD_SIZE         /* Image Size */
  .quad 0               /* Flags */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .quad 0               /* Reserved */
  .ascii "ARM\x64"      /* ARM64 Magic */
  .long 0               /* Reserved */
#endif

_Start:
  mov   x7, x0          /* 保存 ABL 传入的完整设备树物理地址 (含 DTBO/bootargs/initrd/memory) */
  mov   x13, x1         /* 保存 _Payload 原始物理地址，后续用于定位 _Payload + FD_SIZE 的内嵌内核 */

  /* 1) 把 3 MB SILICIUM_UEFI.fd 拷到 FD_BASE (0xA7100000) */
  mov   x4, x1
  ldr   x5, =FD_BASE
  cmp   x4, x5
  beq   _SaveFdt
  ldr   x6, =FD_SIZE

_CopyLoop:
  ldp   x2, x3, [x4], #16
  stp   x2, x3, [x5], #16
  subs  x6, x6, #16
  b.ne  _CopyLoop

_SaveFdt:
  /* 2) 将 ABL 传入的实时 FDT 备份到 0xB7C00000（MemoryMapLib "Kernel" Reserv 区域末尾 4 MB），
   *    确保 UEFI 开了 MMU 后随时安全可读、且不会被 DXE_Heap 覆盖。
   */
  mov   x9, xzr
  mov   x10, xzr
  cbz   x7, _SaveEmbKernel
  tst   x7, #3
  b.ne  _SaveEmbKernel

  ldr   w2, [x7]                /* FDT magic: big-endian 0xD00DFEED -> LE 0xEDFE0DD0 */
  ldr   w3, =0xEDFE0DD0
  cmp   w2, w3
  b.ne  _SaveEmbKernel

  ldr   w2, [x7, #4]            /* FDT totalsize (big-endian) */
  rev   w2, w2
  cmp   w2, #0x40
  b.lo  _SaveEmbKernel
  ldr   w3, =0x00400000         /* 上限 4 MB */
  cmp   w2, w3
  b.hi  _SaveEmbKernel

  mov   w10, w2                 /* x10 = FDT totalsize */

  /* 若 ABL 原始 FDT [x7, x7 + x10) 已完全落在 UEFI Kernel Reserv 映射区 [0xA8000000, 0xB8000000) 内，
   * 直接原地保留（零拷贝，绝不踩坏紧邻的 initrd/bootconfig @ 0xB6A9D000..0xB7FFEAB4）！
   */
  ldr   x2, =0xA8000000
  ldr   x3, =0xB8000000
  cmp   x7, x2
  b.lo  _CopyFdtFallback
  add   x4, x7, x10
  cmp   x4, x3
  b.hi  _CopyFdtFallback
  mov   x9, x7
  b     _SaveEmbKernel

_CopyFdtFallback:
  /* 仅当 ABL FDT 落在 Kernel 映射区外时才备份到 0xB0000000（中间空闲区） */
  ldr   x9, =0xB0000000
_DoCopyFdt:
  mov   x8, x7
  mov   x11, x9
  add   x12, x10, #3
  and   x12, x12, #~3
_CopyFdtLoop:
  ldr   w2, [x8], #4
  str   w2, [x11], #4
  subs  x12, x12, #4
  b.ne  _CopyFdtLoop

_SaveEmbKernel:
  /* 3) 检查 _Payload + FD_SIZE 处是否附带内嵌安卓内核包 ("PISTAKRN", 32 字节头 + LZMA 流)。
   *    安全策略（绝不踩坏 ABL 的 initrd）：
   *    - 若源地址 x8 已在 [0xA8000000, 0xB7C00000)（UEFI Kernel Reserv 映射区，且 ABL 已保证不与 initrd 重叠），
   *      直接原地保留，零拷贝！
   *    - 若源地址落在区间外（如 0x80000000 或 >0xE0000000），拷到实测安全区 0xA8000000（Run 1 已验证
   *      0xA8000000..0xAA700000 与 initrd/FDT 完全不重叠），解压到 DXE_Heap 后再覆盖加载内核。
   */
  mov   x14, xzr                /* x14 = EmbKrnAddr (0 = 无) */
  mov   x15, xzr                /* x15 = EmbKrnTotal (32 + CompSize) */

  ldr   x6, =FD_SIZE
  add   x8, x13, x6             /* x8 = _Payload + FD_SIZE */

  ldr   x2, [x8]                /* Magic */
  ldr   x3, =0x4E524B4154534950 /* "PISTAKRN" */
  cmp   x2, x3
  b.ne  _WriteHandoff

  ldr   x2, [x8, #24]           /* CompSize (未压缩时等于 RawSize) */
  cbz   x2, _WriteHandoff
  add   x15, x2, #32            /* Total = 32 B header + PayloadSize */
  ldr   x3, =0x04000000         /* 上限 64 MB（足够容纳 36 MB 未压缩内核） */
  cmp   x15, x3
  b.hi  _EmbInvalid

  /* 若源区间 [x8, x8 + x15) 已完全落在 [0xA8000000, 0xB7C00000) 内，直接原地保留！ */
  ldr   x2, =0xA8000000
  ldr   x3, =0xB7C00000
  cmp   x8, x2
  b.lo  _CopyEmbToSafe
  add   x4, x8, x15
  cmp   x4, x3
  b.hi  _CopyEmbToSafe
  mov   x14, x8
  b     _WriteHandoff

_CopyEmbToSafe:
  ldr   x14, =0xA8000000        /* 已验证不与 initrd 重叠的安全窗口 */
  mov   x11, x14
  add   x12, x15, #15
  and   x12, x12, #~15          /* 16 字节对齐长度 */
_CopyEmbLoop:
  ldp   x2, x3, [x8], #16
  stp   x2, x3, [x11], #16
  subs  x12, x12, #16
  b.ne  _CopyEmbLoop
  b     _WriteHandoff

_EmbInvalid:
  mov   x14, xzr
  mov   x15, xzr

_WriteHandoff:
  /* 4) 在 FD 末尾 -64 (0xA73FFFC0) 写入 64 字节交接结构 PISTA_ABL_HANDOFF：
   *    +0x00: Magic ("PISTAFDT")
   *    +0x08: OrigFdtAddr (ABL 原始 x0)
   *    +0x10: SavedFdtAddr (0xB7C00000 或 0)
   *    +0x18: SavedFdtSize (字节数)
   *    +0x20: EmbKrnAddr (原地地址或 0xA8000000，0=无)
   *    +0x28: EmbKrnTotal (32 + PayloadSize 或 0)
   *    +0x30: OrigPayloadAddr (ABL 加载 _Payload 的原始物理地址 x13)
   *    +0x38: Reserved (0)
   */
  ldr   x5, =FD_BASE
  ldr   x6, =FD_SIZE
  add   x6, x5, x6
  ldr   x2, =0x5444464154534950
  stp   x2, x7, [x6, #-64]
  stp   x9, x10, [x6, #-48]
  stp   x14, x15, [x6, #-32]
  stp   x13, xzr, [x6, #-16]

_Entry:
  br    x5

_Dead:
  b     _Dead

.text
.ltorg
.balign 16
_Payload:
