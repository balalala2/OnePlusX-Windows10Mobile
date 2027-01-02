#!/usr/bin/env bash
# Build ARM32 UEFI bootpayload.bin (and optionally pack a flashable Android boot.img using your device's stock dt.img)
#
# Usage:
#   ./uefi/build_uefi.sh [DeviceName] [daily|autotwrp] [--edk2-dir /path/to/edk2_deps] [--dt-img /path/to/dt.img]
#
# Examples:
#   ./uefi/build_uefi.sh OnePlusX daily
#   ./uefi/build_uefi.sh OnePlusX daily --dt-img /path/to/stock_dt.img
set -euo pipefail

DEVICE="${1:-OnePlusX}"
PROFILE="${2:-daily}"
shift $(( $# >= 2 ? 2 : $# )) || true

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UEFI_DIR="$ROOT_DIR/uefi"
EDK_ROOT="$ROOT_DIR/.edk2_deps"
DT_IMG=""
OUT_DIR="$ROOT_DIR/out/$DEVICE"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --edk2-dir) EDK_ROOT="$2"; shift 2 ;;
    --dt-img)   DT_IMG="$2"; shift 2 ;;
    --out-dir)  OUT_DIR="$2"; shift 2 ;;
    *) echo "Unknown arg: $1"; exit 1 ;;
  esac
done

DSC="Platforms/${DEVICE}/${DEVICE}Pkg.dsc"
if [ ! -f "$UEFI_DIR/$DSC" ]; then
  echo "ERROR: Platform DSC not found: $UEFI_DIR/$DSC"
  exit 1
fi

if [ ! -d "$EDK_ROOT/edk2" ] || [ ! -d "$EDK_ROOT/edk2-platforms" ]; then
  echo ">>> EDK2 dependencies not found at $EDK_ROOT; running setup_edk2.sh..."
  bash "$UEFI_DIR/setup_edk2.sh" "$EDK_ROOT"
fi

AUTO_TWRP="FALSE"
[ "$PROFILE" = "autotwrp" ] && AUTO_TWRP="TRUE"

# Verify DSDT AML parses cleanly with iasl before building
DSDT_AML="MSM8974Pkg/AcpiTables/OnePlusX_DSDT_PhaseP1_PEP.aml"
if command -v iasl >/dev/null 2>&1; then
  echo ">>> Validating $DSDT_AML with iasl -d..."
  iasl -d -p /tmp/dsdt_chk "$UEFI_DIR/$DSDT_AML" >/dev/null
  rm -f /tmp/dsdt_chk.dsl
fi

mkdir -p "$UEFI_DIR/workspace" "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"
EDK_ROOT="$(cd "$EDK_ROOT" && pwd)"
if [ -n "$DT_IMG" ] && [ -f "$DT_IMG" ]; then
  DT_IMG="$(cd "$(dirname "$DT_IMG")" && pwd)/$(basename "$DT_IMG")"
fi
export PACKAGES_PATH="$EDK_ROOT/edk2:$EDK_ROOT/edk2-platforms:$UEFI_DIR"
export WORKSPACE="$UEFI_DIR/workspace"
export EDK_TOOLS_PATH="$EDK_ROOT/edk2/BaseTools"

set +u
source "$EDK_ROOT/edk2/edksetup.sh" >/dev/null
set -u

NUM_CPUS=$(($(getconf _NPROCESSORS_ONLN) + 2))
echo ">>> Building $DEVICE ($PROFILE, AUTO_TWRP_COOKIE=$AUTO_TWRP) with $NUM_CPUS jobs..."
cd "$UEFI_DIR"
build -n "$NUM_CPUS" -a ARM -t CLANGDWARF -p "$DSC" -b DEBUG \
  -D AUTO_TWRP_COOKIE="$AUTO_TWRP" \
  -D A1_AUDIO=TRUE -D A4_CODEC=TRUE \
  -D S1_SPK=TRUE -D L1_ALS=TRUE -D M1_SDCARD=TRUE -D SIM1_MODEM=TRUE \
  -D PEP_CLOSE_RPM=TRUE \
  -D DSDT_AML="$DSDT_AML"

echo ">>> Building BootShim..."
rm -f "$UEFI_DIR/BootShim/"*.bin "$UEFI_DIR/BootShim/"*.elf
make -C "$UEFI_DIR/BootShim" UEFI_BASE=0x00200000 UEFI_SIZE=0x00100000

PAYLOAD="$OUT_DIR/bootpayload_${DEVICE}_${PROFILE}.bin"
cat "$UEFI_DIR/BootShim/BootShim.bin" \
    "$UEFI_DIR/workspace/Build/${DEVICE}/DEBUG_CLANGDWARF/FV/MSM8974_UEFI.fd" > "$PAYLOAD"
echo ">>> Built payload: $PAYLOAD ($(stat -c%s "$PAYLOAD") bytes)"

if [ -n "$DT_IMG" ]; then
  DUMMY="$OUT_DIR/.dummy_ramdisk"
  : > "$DUMMY"
  OUT_IMG="$OUT_DIR/uefi_${DEVICE}_${PROFILE}.img"
  python3 "$UEFI_DIR/tools/pack_qcdt_bootimg.py" "$PAYLOAD" "$DUMMY" "$DT_IMG" "$OUT_IMG"
  rm -f "$DUMMY"
  echo ">>> Packed bootable image: $OUT_IMG ($(stat -c%s "$OUT_IMG") bytes)"
else
  echo ">>> Tip: pass --dt-img /path/to/your_stock_dt.img to pack a flashable boot.img."
fi
