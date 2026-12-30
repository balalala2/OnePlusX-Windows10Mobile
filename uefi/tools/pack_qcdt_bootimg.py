import hashlib
import os
import struct
import sys


def align(sz, pg=2048):
    return ((sz + pg - 1) // pg) * pg


def pad(data, pg=2048):
    rem = len(data) % pg
    return data if rem == 0 else data + b"\x00" * (pg - rem)


def main():
    if len(sys.argv) != 5:
        sys.exit("Usage: pack_qcdt_bootimg.py <bootpayload.bin> <ramdisk> <dt.img> <out_uefi.img>")

    kernel = open(sys.argv[1], "rb").read()
    ramdisk = open(sys.argv[2], "rb").read()
    dt = b"" if sys.argv[3].lower() in ("none", "null", "/dev/null", "-") else open(sys.argv[3], "rb").read()
    out_path = sys.argv[4]

    page_size = 2048
    k_addr = 0x00008000
    r_addr = 0x01000000
    s_addr = 0x00F00000
    tags_addr = 0x00000100
    cmdline = b"androidboot.hardware=qcom androidboot.bootdevice=msm_sdcc.1"

    # Compute SHA1 id matching Android mkbootimg v0+dt
    h = hashlib.sha1()
    h.update(kernel)
    h.update(struct.pack("<I", len(kernel)))
    h.update(ramdisk)
    h.update(struct.pack("<I", len(ramdisk)))
    h.update(b"")
    h.update(struct.pack("<I", 0))
    h.update(dt)
    h.update(struct.pack("<I", len(dt)))
    img_id = h.digest() + b"\x00" * 12

    hdr = bytearray(page_size)
    hdr[0:8] = b"ANDROID!"
    struct.pack_into(
        "<10I",
        hdr,
        8,
        len(kernel),
        k_addr,
        len(ramdisk),
        r_addr,
        0,
        s_addr,
        tags_addr,
        page_size,
        len(dt),
        0,
    )
    hdr[64 : 64 + len(cmdline)] = cmdline
    hdr[576 : 576 + 32] = img_id

    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(pad(kernel, page_size))
        f.write(pad(ramdisk, page_size))
        f.write(pad(dt, page_size))

    print(f"Packed Qualcomm v0+QCDT boot image: {out_path} ({os.path.getsize(out_path)} bytes)")
    print(f"  kernel={len(kernel)} @ 0x{k_addr:08x}, ramdisk={len(ramdisk)} @ 0x{r_addr:08x}, dt={len(dt)} (magic={dt[:4]})")


if __name__ == "__main__":
    main()
