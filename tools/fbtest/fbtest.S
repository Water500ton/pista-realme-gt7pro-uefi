/*
 * fbtest.S - 最小 arm64 "内核"：只做一件事——把屏幕刷成品红，然后死循环。
 *
 * 用来回答一个问题：ABL 到底有没有把控制权交给我们的镜像？
 *   屏幕变品红  -> BootShim/kernel 已被执行，问题在 Mu UEFI 内部
 *   屏幕不变    -> ABL 根本没跳进来（pvmfw/校验/镜像格式）
 *
 * 帧缓冲地址取自 0xFC800000（xbl_config 里 Display_Reserved，
 * 与 SimpleFbDxe 用的地址一致）。
 */
    .section .text
    .global _start
_start:
    .inst 0x14000010          /* b  entry (0x40) */
    .inst 0xd503201f          /* nop */
    /* arm64 Image header (0x08 .. 0x40) */
    .quad 0                   /* text_offset */
    .quad 0x1000              /* image_size */
    .quad 0                   /* flags */
    .quad 0
    .quad 0
    .quad 0
    .ascii "ARM\x64"
    .long 0
entry:
    ldr  x1, =0xFC800000      /* framebuffer base */
    ldr  w2, =0x00FF00FF      /* ARGB magenta */
    mov  x3, #0x400000        /* 4M pixels，足够盖住 1264x2780 */
1:
    str  w2, [x1], #4
    subs x3, x3, #1
    b.ne 1b
2:
    b    2b

    .ltorg
