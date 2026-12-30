#!/usr/bin/env python3
"""
Unified Driver & Firmware Builder for OnePlus X (onyx) Windows 10 Mobile 15254.603.

Takes YOUR OWN legally obtained donor Qualcomm drivers (Xiaomi Mi 4 LTE W10M FFU) and
YOUR OWN device's stock firmware (NON-HLOS.bin image/ folder), applies all verified
production patches, recomputes PE checksums, and optionally signs with your local test cert.

Example:
  python3 driver-patches/build_all_drivers.py \
      --donor-drivers /path/to/mi4_MainOS/Windows/System32/drivers \
      --non-hlos-images /path/to/stock_non_hlos/image \
      --out ./out/efiesp_drivers \
      --cert <YOUR_LOCAL_CERT_THUMBPRINT>
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
PATCHES = os.path.join(HERE, "patches")

def run_py(script, args):
    cmd = [sys.executable, script] + args
    print(">>>", " ".join(cmd))
    subprocess.run(cmd, check=True)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--donor-drivers", required=True, help="Directory containing stock Mi 4 LTE qc*.sys drivers")
    ap.add_argument("--non-hlos-images", default=None, help="Optional: extracted stock NON-HLOS/image directory for PIL squashing")
    ap.add_argument("--out", required=True, help="Output directory for patched drivers & squashed MBN firmware")
    ap.add_argument("--cert", default=None, help="Optional: Windows CurrentUser\\My SHA1 thumbprint for Authenticode SHA256 signing")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    cert_args = ["--cert", args.cert] if args.cert else []

    jobs = [
        ("patch_qcpep8974.py",   ["QCpep8974.sys", "qcpep8974.sys"],         "qcpep8974.sys"),
        ("patch_qcwlan8974.py",  ["qcwlan8974.sys", "QcaWlan8974.sys"],      "qcwlan8974.sys"),
        ("patch_qcbluetooth.py", ["QcBluetooth8974.sys", "qcbluetooth8974.sys"], "QcBluetooth8974.sys"),
    ]

    for script_name, candidates, out_name in jobs:
        src = None
        for c in candidates:
            p = os.path.join(args.donor_drivers, c)
            if os.path.isfile(p):
                src = p
                break
        if not src:
            print(f"[SKIP] Missing donor driver {candidates[0]} in {args.donor_drivers}")
            continue
        run_py(os.path.join(PATCHES, script_name), ["--src", src, "--out", os.path.join(args.out, out_name)] + cert_args)

    if args.non_hlos_images:
        for stem, out_mbn in (("adsp", "qcadsp8974.mbn"), ("wcnss", "qcwcnss8974.mbn")):
            mdt = os.path.join(args.non_hlos_images, stem + ".mdt")
            if os.path.isfile(mdt):
                run_py(os.path.join(HERE, "squash_pil.py"), [mdt, os.path.join(args.out, out_mbn)])
        mba_mbn = os.path.join(args.non_hlos_images, "mba.mbn")
        if os.path.isfile(mba_mbn):
            import shutil
            shutil.copy2(mba_mbn, os.path.join(args.out, "qcdsp1v28974.mbn"))
            print(f"[OK] Copied {mba_mbn} -> qcdsp1v28974.mbn")

    print(f"\n[DONE] Patched drivers & firmware staged at: {args.out}")

if __name__ == "__main__":
    main()
