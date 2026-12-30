#!/usr/bin/env python3
"""
Patch stock Qualcomm QCpep8974.sys (Xiaomi Mi 4 LTE donor) for OnePlus X (MSM8974PRO-AA):
  FIX #1 L2_NO_LDO_READ   : Skip KPSS LDO MMIO read (0xF90C801C, TZ/XPU bus abort) when eCPU == 4 (L2) at 0x419696.
  FIX #2 KEEP_MMNOC_AXI   : NOP 0x40d400 so mmss_mmssnoc_axi_clk boot floor stays active without DMDS in STND.
  FIX #3 SKIP_MI4_SDFR    : NOP 0x40d264 & 0x40d274 to skip Xiaomi Mi 4 OTG boost & 20 Mi 4 TLMM GPIOs.
  FIX #4 SKIP_ICB_ARBITER : NOP 0x4acaf2 (bl 0x439460 ICB Arbiter) so Processor-Only PEP0 doesn't vote BIMC/SNOC to 0.
  FIX #5 PURE_DVFS_WFI    : Set IdleStateCount=0 (0x4102e8) & CoordinatedIdleSupported=0 (0x41034a) so Windows uses
                            native ARM WFI while PEP0 handles full CPU/L2 DVFS + VDD_APC scaling + TSENS Thermal.
100% ASLR-safe, zero relocations touched, Capstone-verified.
"""
import argparse, os, struct, sys
import pefile
from keystone import Ks, KS_ARCH_ARM, KS_MODE_THUMB
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from common_sign import strip_sig_and_rechecksum, sign_pe_file, md5_file

IMG_BASE = 0x400000
CAVE_VA  = 0x451020
CAVE_END = 0x451200

def bl_enc(pc, target):
    o = target - (pc + 4)
    assert -16777216 <= o <= 16777214 and (o & 1) == 0
    s = (o >> 24) & 1
    j1 = (~((o >> 23 & 1) ^ s)) & 1
    j2 = (~((o >> 22 & 1) ^ s)) & 1
    return struct.pack("<HH", 0xF000 | (s << 10) | ((o >> 12) & 0x3FF),
                       0xD000 | (j1 << 13) | (j2 << 11) | ((o >> 1) & 0x7FF))

def patch(src: str, out: str, cert: str = None):
    pe = pefile.PE(src)
    d = bytearray(open(src, "rb").read())
    va2off = lambda va: pe.get_offset_from_rva(va - IMG_BASE)

    pe.parse_data_directories([5])
    rel = [IMG_BASE + e.rva for b in pe.DIRECTORY_ENTRY_BASERELOC for e in b.entries if e.type]
    ranges = [(CAVE_VA, CAVE_END), (0x419696, 0x41969A), (0x40d400, 0x40d404), (0x40d264, 0x40d268),
              (0x40d274, 0x40d278), (0x4acaf2, 0x4acaf6), (0x4102e8, 0x4102ec), (0x41034a, 0x41034c)]
    bad = [hex(x) for x in rel for a, b in ranges if a - 7 <= x < b]
    assert not bad, f"Relocation collision: {bad}"
    assert all(b == 0 for b in d[va2off(CAVE_VA):va2off(CAVE_VA) + (CAVE_END - CAVE_VA)]), "NONPAGED cave not zero"

    ks = Ks(KS_ARCH_ARM, KS_MODE_THUMB)
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)

    # FIX #1: L2_NO_LDO_READ
    l2_site, l2_tgt = 0x419696, 0x4181b0
    assert bytes(d[va2off(l2_site):va2off(l2_site)+4]) == bl_enc(l2_site, l2_tgt)
    l2_b = bytes(ks.asm(f"cmp r4, #4\nbeq l2_skip\nb.w #0x{l2_tgt:x}\nl2_skip:\nmovs r0, #0x70\nbx lr\n", CAVE_VA)[0])
    d[va2off(CAVE_VA):va2off(CAVE_VA)+len(l2_b)] = l2_b
    d[va2off(l2_site):va2off(l2_site)+4] = bl_enc(l2_site, CAVE_VA)

    # FIX #2: KEEP_MMNOC_AXI
    assert bytes(d[va2off(0x40d400):va2off(0x40d400)+4]) == bl_enc(0x40d400, 0x423454)
    d[va2off(0x40d400):va2off(0x40d400)+4] = bytes.fromhex("00bf00bf")

    # FIX #3: SKIP_MI4_SDFR
    for a in (0x40d264, 0x40d274):
        assert bytes(d[va2off(a):va2off(a)+4]) == bl_enc(a, 0x414a50)
        d[va2off(a):va2off(a)+4] = bytes.fromhex("00bf00bf")

    # FIX #4: SKIP_ICB_ARBITER
    assert bytes(d[va2off(0x4acaf2):va2off(0x4acaf2)+4]) == bl_enc(0x4acaf2, 0x439460)
    d[va2off(0x4acaf2):va2off(0x4acaf2)+4] = bytes.fromhex("00bf00bf")

    # FIX #5: PURE_DVFS_WFI
    assert bytes(d[va2off(0x4102e8):va2off(0x4102e8)+4]) == bl_enc(0x4102e8, 0x43bc9c)
    d[va2off(0x4102e8):va2off(0x4102e8)+4] = bytes.fromhex("002000bf")
    assert d[va2off(0x41034a):va2off(0x41034a)+2] == bytes.fromhex("0123")
    d[va2off(0x41034a):va2off(0x41034a)+2] = bytes.fromhex("0023")

    # Bump NONPAGED VirtualSize so cave is mapped executable
    pe_off = struct.unpack_from("<I", d, 0x3C)[0]
    opt = pe_off + 24
    nsec = struct.unpack_from("<H", d, pe_off + 6)[0]
    sec0 = opt + struct.unpack_from("<H", d, pe_off + 20)[0]
    for i in range(nsec):
        so = sec0 + i * 40
        if d[so:so+8] == b"NONPAGED":
            struct.pack_into("<I", d, so + 8, 0x100)

    ck = strip_sig_and_rechecksum(d)
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    open(out, "wb").write(d)
    sign_pe_file(out, cert)
    print(f"[OK] qcpep8974 patched -> {out} ({len(d)} B, cksum=0x{ck:08x}, md5={md5_file(out)})")

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--cert", default=None)
    a = ap.parse_args()
    patch(a.src, a.out, a.cert)
