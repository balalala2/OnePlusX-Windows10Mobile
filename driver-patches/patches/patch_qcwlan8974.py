#!/usr/bin/env python3
"""
Patch stock Qualcomm qcwlan8974.sys (Xiaomi Mi 4 LTE donor) for OnePlus X WCN3680B:
  - Surgical 4-byte patch at VA 0x004a255e (inside `ol_tx_enqueue`):
      `bl #0x4a2b38` (`ol_tx_queue_addba_check`) -> `nop; nop` (`00 bf 00 bf`)
  - Prevents unconditional TX data queue pause on packet #20 when talking to CNSS.PR.1.4.1 firmware.
  - Zero runtime overhead, zero relocations touched, Capstone-verified.
"""
import argparse, os, struct, sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from common_sign import strip_sig_and_rechecksum, sign_pe_file, md5_file

IMG_BASE = 0x00400000

def patch(src: str, out: str, cert: str = None):
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    data = bytearray(open(src, "rb").read())
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
    opt_off = pe + 24
    assert struct.unpack_from("<I", data, opt_off + 28)[0] == IMG_BASE and nsec == 8

    sec_off, sec_sz = struct.unpack_from("<II", data, opt_off + 128)
    if sec_off and sec_sz:
        del data[sec_off:]
        struct.pack_into("<II", data, opt_off + 128, 0, 0)

    sec_list = []
    for i in range(nsec):
        so = opt_off + opt_sz + i * 40
        sn = data[so:so+8].rstrip(b"\x00").decode("latin1")
        vs, va, rsz, rptr = struct.unpack_from("<IIII", data, so + 8)
        sec_list.append((sn, IMG_BASE + va, vs, rptr, rsz))

    def va2off(va):
        for _, sva, vs, rp, rs in sec_list:
            if sva <= va < sva + max(vs, rs):
                return rp + (va - sva)
        raise ValueError(hex(va))

    # Verify zero relocations intersect 0x4a255e..0x4a2561
    rel_rva, rel_sz = struct.unpack_from("<II", data, opt_off + 136)
    rel_off = va2off(IMG_BASE + rel_rva)
    relocs = set()
    p = rel_off
    while p < rel_off + rel_sz:
        page_rva, blk_sz = struct.unpack_from("<II", data, p)
        if blk_sz == 0: break
        for q in range(p + 8, p + blk_sz, 2):
            e = struct.unpack_from("<H", data, q)[0]
            if (e >> 12) != 0:
                relocs.add(IMG_BASE + page_rva + (e & 0xFFF))
        p += blk_sz
    for a in range(0x4a255e, 0x4a2562):
        assert a not in relocs, f"Relocation collision at 0x{a:08x}"

    o_fix = va2off(0x4a255e)
    orig_ins = list(md.disasm(bytes(data[o_fix:o_fix+4]), 0x4a255e))
    assert len(orig_ins) == 1 and orig_ins[0].mnemonic == "bl" and orig_ins[0].op_str == "#0x4a2b38", orig_ins
    data[o_fix:o_fix+4] = bytes.fromhex("00bf00bf")
    new_ins = list(md.disasm(bytes(data[o_fix:o_fix+4]), 0x4a255e))
    assert [i.mnemonic for i in new_ins] == ["nop", "nop"], new_ins

    ck = strip_sig_and_rechecksum(data)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, "wb").write(data)
    sign_pe_file(out, cert)
    print(f"[OK] qcwlan8974 patched -> {out} ({len(data)} B, cksum=0x{ck:08x}, md5={md5_file(out)})")

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cert", default=None)
    a = ap.parse_args()
    patch(a.src, a.out, a.cert)
