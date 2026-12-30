# Qualcomm Driver Binary Patches & Firmware Squasher

> **Copyright Notice:** This repository contains **zero** proprietary Microsoft, Qualcomm, Xiaomi, or OnePlus binaries. All scripts in this directory patch legally obtained donor binaries locally on your own machine.

## Prerequisites
- Python 3.9+ with `pefile`, `capstone`, and `keystone-engine` (pre-installed in `docker/Dockerfile.edk2`).
- Stock Qualcomm ARM32 drivers extracted from a **Xiaomi Mi 4 LTE** Windows 10 Mobile FFU (`Windows\System32\drivers\`).
- Your device's own stock `NON-HLOS.bin` (`image/` directory containing `wcnss.mdt/.b*`, `adsp.mdt/.b*`, `mba.mdt/.b*`, `modem.mdt/.b*`).
- On Windows, create a local self-signed Test-Signing certificate:
  ```powershell
  .\driver-patches\create_test_cert.ps1
  ```

## Usage
```bash
python3 driver-patches/build_all_drivers.py \
  --donor-drivers /path/to/mi4_MainOS/Windows/System32/drivers \
  --non-hlos-images /path/to/stock_non_hlos/image \
  --out ./out/efiesp_drivers \
  --cert <YOUR_LOCAL_CERT_THUMBPRINT>
```

## Included Patch Scripts
| Script | Target Driver | What It Fixes |
|---|---|---|
| `patches/patch_qcpep8974.py` | `QCpep8974.sys` | 5 fixes for Processor-Only PEP0: `L2_NO_LDO_READ` (fixes 32s XPU reset), `KEEP_MMNOC_AXI`, `SKIP_MI4_SDFR`, `SKIP_ICB_ARBITER`, `PURE_DVFS_WFI` (full CPU/L2 DVFS `1574→576 MHz`, `VDD_APC 1000→775 mV`, TSENS thermal). |
| `patches/patch_qcwlan8974.py` | `qcwlan8974.sys` | 4-byte surgical NOP (`0x4a255e`) eliminating the packet-#20 ADDBA TX-queue deadlock with OnePlus X `CNSS.PR.1.4.1` firmware. |
| `patches/patch_qcbluetooth.py` | `QcBluetooth8974.sys` | Caps RX retry loop to 8 and replaces infinite `KeWaitForSingleObject` with a 3.0s timeout to eliminate PnP deadlock. |
| `patches/patch_mainos_oobe.py` | `SYSTEM` / `SOFTWARE` hives | Resets a live 15254.603 `MainOS` image back to clean Pre-OOBE state while preserving `SAM`/`SECURITY`/`BootstrapData` invariants. |
| `squash_pil.py` | `NON-HLOS.bin` (`*.mdt` + `*.b*`) | Pure-Python equivalent of `linux-msm/pil-squasher` producing TrustZone-verified `qcwcnss8974.mbn`, `qcadsp8974.mbn`, `qcdsp1v28974.mbn`. |
