# Hardware Safety Rules (MSM8974 / OnePlus X)

Follow these non-negotiable safety rules when developing, testing, or flashing Windows 10 Mobile on OnePlus X (`onyx`) or any Snapdragon 801 phone:

1. **NEVER touch bootloader or EFS/NV partitions (`p1..p26` on OnePlus X):**
   - Protected partitions include `modem`, `sbl1`, `dbi`, `DDR`, `aboot`, `rpm`, `tz`, `modemst1`, `modemst2`, `oppodycnvbk`, `oppostanvbk`, `persist`, `recovery` (TWRP), `fsg`, `fsc`, `ssd`, `misc`, `param`, `config`.
   - **NEVER** flash `sbl1.mbn`, `tz.mbn`, `rpm.mbn`, or `emmc_appsboot.mbn` from another device (Xiaomi Mi 4, Lumia, HTC) — QFPROM Secure Boot will reject foreign signatures and hard-brick the device into Qualcomm EDL 9008!
2. **Always back up GPT + EFS + `boot` BEFORE partitioning:**
   - The installer enforces this check and refuses to run without a verified backup directory containing `gpt_stock_pri.bin`, `gpt_stock_bak.bin`, and all 6 EFS/NV images.
3. **Always RAM-boot UEFI before flashing `boot`:**
   - Test new UEFI builds safely in RAM using `fastboot boot uefi.img` before running `fastboot flash boot uefi.img`.
   - **Use `fastboot 37.0.0` (or older) on OnePlus X:** `platform-tools 37.0.3` hangs on `Fetching super (offset=0, size=100000)` against OnePlus X LK!
4. **NEVER run `ntfsfix` or `ntfs-3g -o rw` directly on live phone `p30`/`p31` partitions:**
   - Windows 10 Mobile `MainOS`/`Data` NTFS volumes maintain strict ACLs, reparse points, and registry transaction logs (`HvLE`).
   - On a live device in TWRP, always mount NTFS read-only (`ntfs-3g -o ro`) and use 64-bit verified block patching (`rawio`) or full offline image flashing (`block_patch`).
5. **Avoid unsafe/unclocked MMIO reads in UEFI or kernel drivers:**
   - On MSM8974PRO with OnePlus X TrustZone, reading unclocked or XPU-protected MMIO ranges (e.g., `0xF90C801C` KPSS L2 LDO, `0xFD41A000` CE1 with clocks off, `0xFC401700`, `0xFC19xxxx`) causes an immediate hardware bus abort / reset without BSOD. Always use 32-bit aligned MMIO accesses on clocked, non-XPU registers only.
6. **Use 64-bit I/O (`rawio` / `block_patch`) for eMMC offsets > 4 GiB:**
   - 32-bit BusyBox `dd` inside older TWRP builds can silently wrap or fail when seeking past 4 GiB (e.g., Backup GPT at ~15.75 GiB). Always use `_FILE_OFFSET_BITS=64` helpers (`rawio` / `block_patch`) and verify with `sgdisk -v`.
