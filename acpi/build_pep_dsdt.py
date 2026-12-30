#!/usr/bin/env python3
r"""
Build Processor-Only + Thermal PEP0 DSDT (v2) for OnePlus X (MSM8974PRO-AA):
  - Starts from acpi/fragments/pep_min3.asl (real 0xFC428000 / 0xF9000000 MMIO ranges).
  - Restores CRTC -> {DSGP (PGSD), CCGP (PGCC), MTPS (SPTM), CPGP (PGPC), DMPP (PPMD)}.
  - Keeps PPCC (PPMD) strictly device-free (dummy "\\_SB.UAR1" only; NO "\\_SB.GIO0"!)
    so PEP0 never interferes with qcgpio8974 / Synaptics touch interrupts.
  - Keeps STND -> {"DMPF"} (0 clocks, 0 PMIC votes) so peripheral devices stay untouched.
  - Appends Device(PEP0) + Scope(\_SB_.CPU0..3){Name(_DEP, {\_SB_.PEP0})} AFTER base[36:]
    so all existing device ACPI handles (GIO0/I2C2/TSC1) preserve exact base offsets.

Usage:
  python3 acpi/build_pep_dsdt.py \
    --base uefi/MSM8974Pkg/AcpiTables/OnePlusX_DSDT_PhaseS2_SIM2.aml \
    --out  uefi/MSM8974Pkg/AcpiTables/OnePlusX_DSDT_PhaseP1_PEP.aml
"""
import argparse, os, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default=os.path.join(HERE, "..", "uefi", "MSM8974Pkg", "AcpiTables", "OnePlusX_DSDT_PhaseS2_SIM2.aml"))
    ap.add_argument("--out",  default=os.path.join(HERE, "..", "uefi", "MSM8974Pkg", "AcpiTables", "OnePlusX_DSDT_PhaseP1_PEP.aml"))
    args = ap.parse_args()

    min3_asl = os.path.join(HERE, "fragments", "pep_min3.asl")
    pep_asl  = os.path.join(HERE, "fragments", "pep_p1_cpu.asl")
    dep_asl  = os.path.join(HERE, "fragments", "cpu_dep_pep.asl")
    minasl   = os.path.join(HERE, "minasl.py")

    pep_bin = os.path.join(HERE, ".pep_p1_cpu.bin")
    dep_bin = os.path.join(HERE, ".cpu_dep_pep.bin")

    # Compile PEP0 and CPU0..3 _DEP fragments via minasl.py
    for src, dst in ((pep_asl, pep_bin), (dep_asl, dep_bin)):
        r = subprocess.run([sys.executable, minasl, src, dst], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError(f"minasl failed on {src}:\n{r.stdout}\n{r.stderr}")

    pep_aml = open(pep_bin, "rb").read()
    dep_aml = open(dep_bin, "rb").read()
    os.remove(pep_bin)
    os.remove(dep_bin)

    base = bytearray(open(args.base, "rb").read())
    assert base[:4] == b"DSDT", f"Invalid DSDT header in {args.base}"

    dsdt = base[:36] + base[36:] + pep_aml + dep_aml
    struct.pack_into("<I", dsdt, 4, len(dsdt))
    dsdt[9] = 0
    dsdt[9] = (-sum(dsdt)) & 0xFF
    assert (sum(dsdt) & 0xFF) == 0
    assert b"\\_SB.GIO0" not in pep_aml, "SAFETY: GIO0 must NOT appear inside PEP0 PPCC!"

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    open(args.out, "wb").write(dsdt)
    print(f"DSDT_READY: {args.out} ({len(dsdt)} B, cksum=0x{dsdt[9]:02x})")

if __name__ == "__main__":
    main()
