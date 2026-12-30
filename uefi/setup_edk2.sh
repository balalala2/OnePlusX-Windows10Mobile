#!/usr/bin/env bash
# Fetch and prepare the exact verified EDK2 + edk2-platforms commits for ARM32 CLANGDWARF builds.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EDK_ROOT="${1:-$ROOT_DIR/.edk2_deps}"

mkdir -p "$EDK_ROOT"

if [ ! -d "$EDK_ROOT/edk2/.git" ]; then
  echo ">>> Cloning EDK2 (tag edk2-stable202508.01)..."
  git clone --depth 1 --branch edk2-stable202508.01 https://github.com/tianocore/edk2.git "$EDK_ROOT/edk2"
  git -C "$EDK_ROOT/edk2" submodule update --init --depth 1
fi

if [ ! -d "$EDK_ROOT/edk2-platforms/.git" ]; then
  echo ">>> Cloning edk2-platforms (commit a5e5644d)..."
  git clone https://github.com/tianocore/edk2-platforms.git "$EDK_ROOT/edk2-platforms"
  git -C "$EDK_ROOT/edk2-platforms" checkout a5e5644d0e574da64ed908c7232d1cf5f6720c1f
fi

# Apply ARM32 CLANGDWARF BaseTools + UnicodeCollation compatibility patches
ELF_FILE="$EDK_ROOT/edk2/BaseTools/Source/C/GenFw/Elf32Convert.c"
if ! grep -q "case R_ARM_PC13:" "$ELF_FILE"; then
  echo ">>> Patching GenFw Elf32Convert.c for R_ARM_PC13..."
  sed -i '/case R_ARM_REL32:/a\        case R_ARM_PC13:' "$ELF_FILE"
fi

UNI_FILE="$EDK_ROOT/edk2/MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/UnicodeCollationEng.c"
if grep -q "EFI_STATUS  Status;" "$UNI_FILE"; then
  sed -i 's/EFI_STATUS  Status;/EFI_STATUS  Status = EFI_SUCCESS;/' "$UNI_FILE"
fi

if [ ! -x "$EDK_ROOT/edk2/BaseTools/Source/C/bin/GenFw" ]; then
  echo ">>> Building EDK2 BaseTools..."
  make -C "$EDK_ROOT/edk2/BaseTools" -j"$(nproc)"
fi

echo ">>> EDK2 dependencies ready at: $EDK_ROOT"
