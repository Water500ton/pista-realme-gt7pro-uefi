#!/usr/bin/env python3
"""
Pista USB-C Virtual Disk Host Server (Linux PC -> realme GT7 Pro over USB-C)

Exposes a local raw disk image file on your Linux PC as a virtual SCSI/Block
disk to both UEFI (PistaUsbBlk) and Windows 11 ARM64 (pista_usb_disk.sys) over
the standard USB-C cable (VID=0x18D1, PID=0x9090, zero extra hardware).

Usage:
  sudo python3 tools/pista_usb_disk_server.py /path/to/win11_usbdisk.img --create-gb 64
"""
import argparse
import ctypes
import ctypes.util
import os
import struct
import sys
import time

VID = 0x18D1
PID = 0x9090
EP_OUT = 0x01  # Host -> Phone
EP_IN = 0x81   # Phone -> Host

REQ_MAGIC = 0x4B4C4250  # 'PBLK'
RSP_MAGIC = 0x50535250  # 'PRSP'

OP_INFO = 1
OP_READ = 2
OP_WRITE = 3
OP_FLUSH = 4

SECTOR_SIZE = 512
MAX_SECTORS = 128  # 64 KiB
REQ_FMT = "<IIHHIQQ"
RSP_FMT = "<IIIIQQ"
HDR_SIZE = 32

assert struct.calcsize(REQ_FMT) == HDR_SIZE
assert struct.calcsize(RSP_FMT) == HDR_SIZE

# libusb-1.0 error codes
LIBUSB_SUCCESS = 0
LIBUSB_ERROR_TIMEOUT = -7
LIBUSB_ERROR_NO_DEVICE = -4
LIBUSB_ERROR_PIPE = -9
LIBUSB_ERROR_IO = -1


class LibUsb:
    def __init__(self):
        path = ctypes.util.find_library("usb-1.0") or "libusb-1.0.so.0"
        self.lib = ctypes.CDLL(path)

        self.lib.libusb_init.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
        self.lib.libusb_init.restype = ctypes.c_int

        self.lib.libusb_exit.argtypes = [ctypes.c_void_p]
        self.lib.libusb_exit.restype = None

        self.lib.libusb_open_device_with_vid_pid.argtypes = [
            ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint16
        ]
        self.lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p

        self.lib.libusb_close.argtypes = [ctypes.c_void_p]
        self.lib.libusb_close.restype = None

        self.lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.libusb_claim_interface.restype = ctypes.c_int

        self.lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.libusb_release_interface.restype = ctypes.c_int

        self.lib.libusb_set_auto_detach_kernel_driver.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.libusb_set_auto_detach_kernel_driver.restype = ctypes.c_int

        self.lib.libusb_clear_halt.argtypes = [ctypes.c_void_p, ctypes.c_uint8]
        self.lib.libusb_clear_halt.restype = ctypes.c_int

        self.lib.libusb_bulk_transfer.argtypes = [
            ctypes.c_void_p,
            ctypes.c_uint8,
            ctypes.c_char_p,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_int),
            ctypes.c_uint,
        ]
        self.lib.libusb_bulk_transfer.restype = ctypes.c_int

        self.ctx = ctypes.c_void_p()
        rc = self.lib.libusb_init(ctypes.byref(self.ctx))
        if rc != 0:
            raise RuntimeError(f"libusb_init failed: {rc}")

    def close(self):
        if self.ctx:
            self.lib.libusb_exit(self.ctx)
            self.ctx = ctypes.c_void_p()

    def open_phone(self):
        return self.lib.libusb_open_device_with_vid_pid(self.ctx, VID, PID)

    def bulk_read(self, handle, length, timeout_ms=2000):
        buf = ctypes.create_string_buffer(length)
        transferred = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            handle, EP_IN, buf, length, ctypes.byref(transferred), timeout_ms
        )
        return rc, buf.raw[: transferred.value]

    def bulk_write(self, handle, data: bytes, timeout_ms=5000):
        transferred = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            handle, EP_OUT, data, len(data), ctypes.byref(transferred), timeout_ms
        )
        return rc, transferred.value

    def bulk_read_exact(self, handle, length, timeout_ms=5000):
        chunks = bytearray()
        while len(chunks) < length:
            rc, part = self.bulk_read(handle, length - len(chunks), timeout_ms)
            if rc != 0:
                return rc, bytes(chunks)
            if not part:
                return LIBUSB_ERROR_IO, bytes(chunks)
            chunks.extend(part)
        return 0, bytes(chunks)

    def bulk_write_exact(self, handle, data: bytes, timeout_ms=5000):
        view = memoryview(data)
        off = 0
        while off < len(data):
            rc, n = self.bulk_write(handle, bytes(view[off:]), timeout_ms)
            if rc != 0:
                return rc
            if n <= 0:
                return LIBUSB_ERROR_IO
            off += n
        return 0


class DiskBackend:
    def __init__(self, path: str, create_gb: int = 0, readonly: bool = False):
        self.path = path
        self.readonly = readonly
        if not os.path.exists(path):
            if create_gb <= 0:
                raise FileNotFoundError(
                    f"Image {path} does not exist (pass --create-gb 64 to create sparse image)"
                )
            os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
            with open(path, "wb") as f:
                f.truncate(create_gb * 1024 * 1024 * 1024)
            print(f"[disk] Created sparse {create_gb} GiB image: {path}", flush=True)

        mode = "rb" if readonly else "r+b"
        self.fp = open(path, mode, buffering=0)
        self.size = os.fstat(self.fp.fileno()).st_size
        self.total_blocks = self.size // SECTOR_SIZE
        if self.total_blocks == 0:
            raise ValueError(f"Image {path} is empty")

    def read_blocks(self, lba: int, count: int) -> bytes:
        if count == 0 or count > MAX_SECTORS or lba + count > self.total_blocks:
            return b""
        self.fp.seek(lba * SECTOR_SIZE)
        data = self.fp.read(count * SECTOR_SIZE)
        if len(data) < count * SECTOR_SIZE:
            data += b"\x00" * (count * SECTOR_SIZE - len(data))
        return data

    def write_blocks(self, lba: int, count: int, data: bytes) -> bool:
        if self.readonly:
            return False
        if count == 0 or count > MAX_SECTORS or lba + count > self.total_blocks:
            return False
        if len(data) != count * SECTOR_SIZE:
            return False
        self.fp.seek(lba * SECTOR_SIZE)
        self.fp.write(data)
        return True

    def flush(self):
        if not self.readonly:
            self.fp.flush()
            os.fsync(self.fp.fileno())


def serve_session(usb: LibUsb, handle, disk: DiskBackend):
    usb.lib.libusb_set_auto_detach_kernel_driver(handle, 1)
    rc = usb.lib.libusb_claim_interface(handle, 0)
    if rc != 0:
        print(f"[usb] claim_interface failed: {rc} (try running with sudo)", flush=True)
        return

    print(
        f"[usb] Connected to realme GT7 Pro ({VID:04x}:{PID:04x}) | "
        f"Serving {disk.path} ({disk.total_blocks} sectors = {disk.size / (1024**3):.2f} GiB)",
        flush=True,
    )

    rd_bytes = 0
    wr_bytes = 0
    req_cnt = 0
    t_last = time.monotonic()

    try:
        while True:
            rc, hdr = usb.bulk_read(handle, HDR_SIZE, timeout_ms=1000)
            if rc == LIBUSB_ERROR_TIMEOUT:
                continue
            if rc == LIBUSB_ERROR_PIPE:
                usb.lib.libusb_clear_halt(handle, EP_IN)
                continue
            if rc != 0:
                print(f"[usb] Disconnected (rc={rc}); waiting for reconnect...", flush=True)
                break
            if len(hdr) != HDR_SIZE:
                print(f"[usb] Short request header ({len(hdr)} B), ignoring", flush=True)
                continue

            magic, seq, op, _res, count, lba, _res2 = struct.unpack(REQ_FMT, hdr)
            if magic != REQ_MAGIC:
                print(f"[usb] Bad request magic 0x{magic:08x}", flush=True)
                continue

            req_cnt += 1
            if op == OP_INFO:
                rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 0, SECTOR_SIZE, disk.total_blocks, 0)
                if usb.bulk_write_exact(handle, rsp) != 0:
                    break
                print(f"[blk] INFO seq={seq} -> {disk.total_blocks} sectors", flush=True)

            elif op == OP_READ:
                data = disk.read_blocks(lba, count)
                if not data:
                    rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 1, SECTOR_SIZE, disk.total_blocks, 0)
                    if usb.bulk_write_exact(handle, rsp) != 0:
                        break
                else:
                    rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 0, SECTOR_SIZE, disk.total_blocks, 0)
                    if usb.bulk_write_exact(handle, rsp) != 0:
                        break
                    if usb.bulk_write_exact(handle, data) != 0:
                        break
                    rd_bytes += len(data)

            elif op == OP_WRITE:
                nbytes = count * SECTOR_SIZE
                if count == 0 or count > MAX_SECTORS:
                    rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 1, SECTOR_SIZE, disk.total_blocks, 0)
                    if usb.bulk_write_exact(handle, rsp) != 0:
                        break
                    continue
                rc_d, payload = usb.bulk_read_exact(handle, nbytes, timeout_ms=5000)
                if rc_d != 0:
                    print(f"[usb] Write payload error rc={rc_d}", flush=True)
                    break
                ok = disk.write_blocks(lba, count, payload)
                status = 0 if ok else 2
                rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, status, SECTOR_SIZE, disk.total_blocks, 0)
                if usb.bulk_write_exact(handle, rsp) != 0:
                    break
                if ok:
                    wr_bytes += nbytes

            elif op == OP_FLUSH:
                disk.flush()
                rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 0, SECTOR_SIZE, disk.total_blocks, 0)
                if usb.bulk_write_exact(handle, rsp) != 0:
                    break

            else:
                rsp = struct.pack(RSP_FMT, RSP_MAGIC, seq, 3, SECTOR_SIZE, disk.total_blocks, 0)
                if usb.bulk_write_exact(handle, rsp) != 0:
                    break

            now = time.monotonic()
            if now - t_last >= 2.0:
                print(
                    f"[stat] req={req_cnt} read={rd_bytes / (1024*1024):.1f} MiB "
                    f"write={wr_bytes / (1024*1024):.1f} MiB (last op={op} lba={lba} cnt={count})",
                    flush=True,
                )
                t_last = now
    finally:
        disk.flush()
        usb.lib.libusb_release_interface(handle, 0)


def self_test():
    tmp = "/tmp/pista_usbblk_selftest.img"
    if os.path.exists(tmp):
        os.unlink(tmp)
    disk = DiskBackend(tmp, create_gb=1)
    assert disk.total_blocks == (1024**3) // 512
    pat = b"PISTA_USBBLK_OK!" * 32
    assert disk.write_blocks(10, 1, pat)
    disk.flush()
    assert disk.read_blocks(10, 1) == pat
    assert struct.unpack(REQ_FMT, struct.pack(REQ_FMT, REQ_MAGIC, 1, OP_READ, 0, 8, 123, 0))[0] == REQ_MAGIC
    assert struct.unpack(RSP_FMT, struct.pack(RSP_FMT, RSP_MAGIC, 1, 0, 512, disk.total_blocks, 0))[0] == RSP_MAGIC
    disk.fp.close()
    os.unlink(tmp)
    usb = LibUsb()
    usb.close()
    print("pista_usb_disk_server.py self-test: PASS")


def main():
    ap = argparse.ArgumentParser(description="Pista USB-C Virtual Disk Host Server")
    ap.add_argument("image", nargs="?", help="Path to raw disk image on PC")
    ap.add_argument("--create-gb", type=int, default=0, help="Auto-create sparse image of N GiB")
    ap.add_argument("--readonly", action="store_true", help="Expose disk read-only")
    ap.add_argument("--self-test", action="store_true", help="Run host unit test and exit")
    args = ap.parse_args()

    if args.self_test:
        self_test()
        return

    if not args.image:
        ap.error("image path is required (or use --self-test)")

    disk = DiskBackend(args.image, create_gb=args.create_gb, readonly=args.readonly)
    usb = LibUsb()
    print(
        f"[host] Pista USB-C Virtual Disk Server ready: {disk.path} "
        f"({disk.size / (1024**3):.2f} GiB). Waiting for {VID:04x}:{PID:04x}...",
        flush=True,
    )

    try:
        while True:
            handle = usb.open_phone()
            if not handle:
                time.sleep(0.25)
                continue
            try:
                serve_session(usb, handle, disk)
            finally:
                usb.lib.libusb_close(handle)
            time.sleep(0.3)
    except KeyboardInterrupt:
        print("\n[host] Shutting down cleanly.", flush=True)
    finally:
        disk.flush()
        usb.close()


if __name__ == "__main__":
    main()
