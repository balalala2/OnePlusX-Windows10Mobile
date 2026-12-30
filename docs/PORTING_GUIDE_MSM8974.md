# Porting Guide: Windows 10 Mobile on Snapdragon 801 (`MSM8974` / `MSM8974PRO`)

This guide walks through porting this repository from **OnePlus X (`onyx`)** to another Snapdragon 801 device (e.g., OnePlus One `bacon`, Sony Xperia Z2/Z3, LG G3, Nexus 5, Samsung Galaxy S5).

---

## 1. Prerequisites & Extraction From Your Target Device
1. **Unlocked Bootloader + Working TWRP Recovery** on your target phone.
2. **Full Mandatory Backup** of your stock GPT, `boot`, `recovery`, `persist`, and **ALL EFS/NV partitions** before making any partition changes.
3. Extract your device's **stock Linux DTB** (`dt.img` / `fdt_*.dtb`) from your stock Android `boot.img` and decompile it with `dtc -I dtb -O dts`.
4. Extract your device's **stock `NON-HLOS.bin`** (`image/` folder containing `wcnss.mdt/.b*`, `adsp.mdt/.b*`, `mba.mdt/.b*`, `modem.mdt/.b*`).
5. Obtain a **Xiaomi Mi 4 LTE** (`cancro`, `MSM8974PRO`) Windows 10 Mobile `15254.603` donor image for compatible ARM32 Qualcomm drivers.

---

## 2. Step-by-Step Platform Bring-Up

### Phase A — Memory Map & SimpleFB Boot
1. Copy `uefi/Platforms/OnePlusX/` to `uefi/Platforms/<YourDevice>/`.
2. Inspect `memory@0` and `reserved-memory` in your decompiled Linux DTS and update `DeviceMemoryMap.h`:
   - Match your exact RAM bank ranges (2 GB vs 3 GB LPDDR3).
   - Reserve the PIL carveout region (`0x05A00000..0x0FA00000` on OnePlus X) so Windows never allocates OS pages over TrustZone-protected ADSP/Modem/WCNSS/SMEM regions.
   - Set `PcdMipiFrameBufferAddress`, width, and height to match your LK splash framebuffer (usually `0x03200000` on MSM8974).
3. Test your UEFI on RAM first: `fastboot boot uefi_<YourDevice>.img`.

### Phase B — SMP, Clocks, USB, Touch, Buttons & Battery
- **4-Core Krait 400 + L2 Bring-Up (`MpParkDxe.c`):** Ensure `KraitMuxSetSel(Cpmr, 2, 0, MirrorLpl)` is executed so `L2CPMR[3:0] == 1` (required by `QCpep8974` `HAL_clk_KraitDetectMuxConfig`, otherwise BugCheck `0x14E ("qpe0", P2=1)`).
- **Touchscreen (`TSC1` in DSDT):** Find your touch controller power rail (`PM8941 LDOxx`), I2C bus (`I2C1..I2C12`), slave address, and `GpioInt` pin from your DTS.
  - For Synaptics RMI4 controllers, keep `Touch\CONTROLLERSETTINGS`: `NoSleep=1`, `SleepMode=0`, `ReportingMode=0` and `EnhancedPowerManagementEnabled=0` to prevent post-lock touch freezes.
  - Always use `GpioInt(Edge, ActiveLow)` (never `Level, ActiveLow`, which causes interrupt storms and PMIC watchdog resets when touch idles).

### Phase C — Display, Adreno 330 GPU & Wi-Fi/BT (`WCN3680`)
- **Command-Mode AMOLED / LCD (`qcdxkm8974.sys`):**
  - Disable Mi 4 LCD `DSPP0_OP_MODE` (`0x00130000 -> 0x00000000`) for clean AMOLED color passthrough.
  - Mux the hardware TE pin (`TLMM GPIO 12 = FUNC_1 = MDP_VSYNC_P` on OnePlus X) so `PP0` phase-locks to the panel's real 60.00 Hz TE pulse (zero tearing).
- **TrustZone PIL Authentication (`PIL_START` SMC `0x805`):**
  - Always squash **YOUR target device's own** stock `wcnss`/`adsp`/`mba` firmware with `driver-patches/squash_pil.py` so your device's QFPROM Secure Boot accepts the ELF hash segment!
  - Enable **Crypto Engine 1 (`CE1`)** clocks (`GPLL0 -> CE1_CFG_RCGR`, `APCS_CLOCK_BRANCH_ENA_VOTE |= BIT3|4|5`) in `MSM8974PkgDxe.c` before `ExitBootServices`, otherwise `tzbsp_pil_auth_reset_ns` triggers an instant NOC bus abort reading `0xFD41A000`!
- **Wi-Fi Data Plane (`qcwlan8974.sys`):**
  - Apply `driver-patches/patches/patch_qcwlan8974.py` (4-byte NOP at `0x4a255e`) if your stock `wcnss` firmware is `CNSS.PR.1.4.1` (missing `WLAN_HAL_DEL_BA_IND`).
  - Provision `C:\DPP\QCOM\WLAN_CLPC.PROVISION` (`29,816 B` `WCNSS_qcom_wlan_nv.bin`) and `C:\DPP\QCOM\WLAN.PROVISION` (exact **27 bytes**: `01 00 04` + 4×6-byte MACs — NEVER put 29 KB NV into `WLAN.PROVISION`, as `ol_nv_readMultiMacAddress` reads into a 32-byte stack buffer!).

### Phase D — Power Management (`PEP0` Processor-Only DVFS + Thermal)
1. Enable `-D PEP_CLOSE_RPM=TRUE` so UEFI closes its RPM SMD channel before `ExitBootServices` (`qcpep` opens it cleanly without 65s `rpm_smd_up` hangs).
2. Apply all 5 verified fixes in `driver-patches/patches/patch_qcpep8974.py`:
   - `L2_NO_LDO_READ` (avoids XPU reset reading `0xF90C801C` for `eCPU == 4`),
   - `KEEP_MMNOC_AXI`, `SKIP_MI4_SDFR`, `SKIP_ICB_ARBITER`, and `PURE_DVFS_WFI`.
3. In ACPI DSDT (`acpi/build_pep_dsdt.py`):
   - **Append** `Device(PEP0)` and `Scope(\_SB_.CPU0..3) { Name(_DEP, Package(0x1) { \_SB_.PEP0 }) }` **after** all base devices so `acpi.sys` holds `FxPPM` until `qcpep` registers AND all existing ACPI device handles (`GIO0/I2C2/TSC1`) keep their exact original indices!
   - **NEVER include `\\_SB.GIO0` in `PPMD -> PPCC`** — letting `PEP0` claim `GIO0` breaks top-edge Notification/Action Center swipe gestures!

---

## 3. Adapting the 1-Click Installer & Revert Toolkit
1. Copy `installer/scripts/device_profiles/oneplus_onyx.json` to `<your_device>.json`.
2. Update `ProtectedPartCheck`, `ProtectedLastPartIndex`, `Wp10FirstLba`, `MinEmmcSectors`, `MaxEmmcSectors`, and `VendorOuiHex` to match your stock GPT.
3. Verify round-trip GPT generation (`Android -> WP10 -> Android`) with `sgdisk -v` offline on a sparse image before ever touching hardware!
