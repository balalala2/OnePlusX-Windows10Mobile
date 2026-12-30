#!/usr/bin/env python3
"""
Patch stock Qualcomm QcBluetooth8974.sys (Xiaomi Mi 4 LTE donor) for OnePlus X WCN3680B:
  - Cave A (non-paged .text @ 0x40BFE0): caps RX completion retries to 8 via PC-relative BSS
    counter @ 0x40EDF4 (eliminates 100%-CPU infinite RX storm).
  - Cave B (PAGE @ 0x410B20): replaces infinite KeWaitForSingleObject(..., NULL) at 0x407738
    with a finite 3.0s relative timeout (eliminates PnP deadlock).
100% ASLR-safe, zero relocations touched, Capstone-verified.
"""
import argparse, os, struct, sys
from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from common_sign import strip_sig_and_rechecksum, sign_pe_file, md5_file

def encode_bl(from_va, to_va):
    disp = to_va - (from_va + 4)
    s  = (disp >> 24) & 1; i1 = (disp >> 23) & 1; i2 = (disp >> 22) & 1
    j1 = (~(i1 ^ s)) & 1; j2 = (~(i2 ^ s)) & 1
    return struct.pack("<HH",
        0xF000 | (s << 10) | ((disp >> 12) & 0x3FF),
        0xD000 | (j1 << 13) | (j2 << 11) | ((disp >> 1) & 0x7FF))

def patch(src: str, out: str, cert: str = None):
    data = bytearray(open(src, "rb").read())
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    IMG_BASE = struct.unpack_from("<I", data, opt + 28)[0]
    assert IMG_BASE == 0x400000

    sec_off, sec_sz = struct.unpack_from("<II", data, opt + 128)
    if sec_off and sec_sz:
        del data[sec_off:]
        struct.pack_into("<II", data, opt + 128, 0, 0)

    secs, sec_list = {}, []
    for i in range(nsec):
        so = opt + opt_sz + i * 40
        nm = data[so:so+8].rstrip(b"\x00").decode(errors="ignore")
        vs, va, rs, rp = struct.unpack_from("<IIII", data, so + 8)
        secs[nm] = (so, IMG_BASE + va, vs, rp, rs)
        sec_list.append((nm, IMG_BASE + va, vs, rp, rs))

    def va2o(va):
        for _, sva, vs, rp, rs in sec_list:
            if sva <= va < sva + max(vs, rs):
                return rp + (va - sva)
        raise ValueError(hex(va))

    rel_rva, rel_sz = struct.unpack_from("<II", data, opt + 136)
    rel_off = va2o(IMG_BASE + rel_rva)
    relocs = set()
    p = rel_off
    while p < rel_off + rel_sz:
        prva, bsz = struct.unpack_from("<II", data, p)
        if bsz == 0: break
        for q in range(p + 8, p + bsz, 2):
            e = struct.unpack_from("<H", data, q)[0]
            if (e >> 12) != 0:
                relocs.add(IMG_BASE + prva + (e & 0xFFF))
        p += bsz

    def assert_no_reloc(va, sz):
        for a in range(va, va + sz):
            assert a not in relocs, f"Relocation hit at 0x{a:06x}"

    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)

    CAVE_TX, CNT_VA = 0x40BFE0, 0x40EDF4
    def asm_retry(d_cnt):
        return bytes(ks.asm(f"""
            ldr  r2, c_dcnt
            add  r2, pc
            ldr  r3, [r2]
            cmp  r3, #8
            bhs  r_stop
            adds r3, #1
            str  r3, [r2]
            b.w  #0x406804
        r_stop:
            movs r0, #0
            bx   lr
            .balign 4
        c_dcnt: .word {d_cnt}
        """, CAVE_TX)[0])
    b_t = asm_retry(0)
    p_add = [i.address for i in md.disasm(b_t, CAVE_TX) if i.mnemonic == "add" and i.op_str == "r2, pc"][0]
    b_retry = asm_retry(CNT_VA - (p_add + 4))
    assert len(b_retry) <= 32

    CAVE_PG = 0x410B20
    b_wait = bytes(ks.asm("""
        push {r5, lr}
        sub  sp, #16
        ldr  r5, c_tlo
        str  r5, [sp, #8]
        mvn  r5, #0
        str  r5, [sp, #12]
        add  r5, sp, #8
        str  r5, [sp, #0]
        blx  r4
        add  sp, #16
        pop  {r5, pc}
        .balign 4
    c_tlo: .word 0xfe363c80
    """, CAVE_PG)[0])
    assert len(b_wait) <= 224

    assert all(x == 0 for x in data[va2o(CAVE_TX):va2o(CAVE_TX)+len(b_retry)])
    assert all(x == 0 for x in data[va2o(CAVE_PG):va2o(CAVE_PG)+len(b_wait)])
    assert_no_reloc(CAVE_TX, len(b_retry))
    assert_no_reloc(CAVE_PG, len(b_wait))
    data[va2o(CAVE_TX):va2o(CAVE_TX)+len(b_retry)] = b_retry
    data[va2o(CAVE_PG):va2o(CAVE_PG)+len(b_wait)]  = b_wait

    struct.pack_into("<I", data, secs[".text"][0] + 8, 0xB000)
    struct.pack_into("<I", data, secs["PAGE"][0]  + 8, 0x0C00)
    struct.pack_into("<I", data, secs[".data"][0] + 8, 0x0E00)

    o_r = va2o(0x4071CA)
    assert_no_reloc(0x4071CA, 4)
    ins_r = list(md.disasm(data[o_r:o_r+4], 0x4071CA))[0]
    assert ins_r.mnemonic == "bl" and ins_r.op_str == "#0x406804", ins_r
    data[o_r:o_r+4] = encode_bl(0x4071CA, CAVE_TX)

    o_w = va2o(0x407738)
    assert_no_reloc(0x407738, 4)
    assert bytes(data[o_w:o_w+4]) == bytes.fromhex("0093a047")
    data[o_w:o_w+4] = encode_bl(0x407738, CAVE_PG)

    ck = strip_sig_and_rechecksum(data)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, "wb").write(data)
    sign_pe_file(out, cert)
    print(f"[OK] QcBluetooth8974 patched -> {out} ({len(data)} B, cksum=0x{ck:08x}, md5={md5_file(out)})")

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cert", default=None)
    a = ap.parse_args()
    patch(a.src, a.out, a.cert)
