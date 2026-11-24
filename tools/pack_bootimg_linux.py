#!/usr/bin/env python3
"""
Pack arm64 Linux boot image for pista UEFI
Structure: kernel Image at 0x80080000, DTB at 0x80f00000
"""
import struct, sys, os

def pack_bootimg(kernel_path, dtb_path, output_path):
    """
    Simple boot image: kernel + ramdisk + DTB
    No compression for simplicity
    """
    with open(kernel_path, 'rb') as f:
        kernel = f.read()
    
    dtb = b''
    if dtb_path and os.path.exists(dtb_path):
        with open(dtb_path, 'rb') as f:
            dtb = f.read()
    
    # Minimal ramdisk (cpio format, empty)
    ramdisk = b'070701' + b'\0' * 50 + b'TRAILER!!!\0' + b'\0' * 10
    
    boot_img = kernel + dtb + ramdisk
    
    with open(output_path, 'wb') as f:
        f.write(boot_img)
    
    print(f"Boot image: {len(kernel)} (kernel) + {len(dtb)} (dtb) + {len(ramdisk)} (ramdisk)")
    print(f"Total: {len(boot_img)} bytes -> {output_path}")

if __name__ == '__main__':
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <kernel> <dtb> [output]")
        sys.exit(1)
    
    output = sys.argv[3] if len(sys.argv) > 3 else 'boot.img'
    pack_bootimg(sys.argv[1], sys.argv[2], output)
