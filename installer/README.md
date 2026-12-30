# OnePlus X Windows 10 Mobile 1-Click Installer & Android Revert Toolkit

This toolkit safely partitions, flashes, and reverts OnePlus X (`onyx`) between **Android** and **Windows 10 Mobile `15254.603`** via **TWRP + Fastboot**, without ever touching `p1..p26` (Bootloader, TrustZone, TWRP, `persist`, or EFS/IMEI partitions `p10..p13, p17, p18`).

## Pre-Built Flashable ROM Bundle
If you do not want to compile UEFI and patch donor drivers yourself, download the complete self-contained Flashable ROM bundle (`~1.86 GiB`, includes `adb.exe`, legacy `fastboot.exe 37.0.0`, TWRP static helpers, and SHA256-verified pre-OOBE images):

- **Download Link (Google Drive):** [OnePlusX_WP10_15254_Flashable](https://drive.google.com/drive/folders/1t1KZPXQ6wlxxuNk6PGn-g_wQD8qELxVk?usp=sharing)
- **UEFI Daily Image (`uefi_p2_pep_daily.img` v2):** Available in [GitHub Releases](../../releases)

## Building `tools/twrp_bins` From Source (Optional)
```bash
docker run --rm -v "$PWD:/workspace" msm8974-wp10-edk2 make -C /workspace/installer/twrp_helpers
mkdir -p installer/tools/twrp_bins
cp installer/twrp_helpers/rawio installer/twrp_helpers/block_patch installer/tools/twrp_bins/
```

## Critical Note on `fastboot.exe` Version
> **IMPORTANT:** Android `platform-tools 37.0.3` `fastboot.exe` hangs indefinitely on `Fetching super (offset=0, size=100000)` when flashing `boot` on OnePlus X LK! Always place **`fastboot.exe` version `37.0.0`** (or older) inside `installer/tools/`.

## Usage (Windows 10 / 11 — Zero Python/SDK Required)
1. Boot your unlocked OnePlus X into **TWRP Recovery** (`Vol Down + Power`) and connect USB.
2. **Mandatory Backup:** Run `00_CHECK_AND_BACKUP_ANDROID.bat` (backs up stock GPT, `boot`, `recovery`, `persist`, and all 6 EFS/NV partitions to `backups/<serial>_android_stock/`).
3. **Install Windows 10 Mobile:** Run `01_INSTALL_WP10.bat` (extracts your device's own Wi-Fi/BT MAC from `persist`, switches `p27..p31` atomically via 64-bit `rawio` + `sgdisk -v`, flashes & MD5-verifies all partitions, and flashes UEFI Daily via `fastboot`).
4. **Revert to Android at Any Time:** Boot TWRP and run `02_REVERT_TO_ANDROID.bat` (restores stock Android GPT + formats `ext4` or restores your backed-up `system_android.img` + `boot.img`).
