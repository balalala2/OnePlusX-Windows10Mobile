# Architecture & Engineering Breakthrough Notes

Summary of the major root causes solved while bringing up Windows 10 Mobile `15254.603` on OnePlus X (`MSM8974PRO-AA`):

## 1. Power Management (`PEP0` `QCpep8974.sys`) — All 5 Blockers Solved
1. **65s `rpm_smd_up` hang:** UEFI left the RPM SMD channel open after `ExitBootServices`. Fixed by calling `RpmSmdClose()` in `MSM8974PkgDxe.c` under `#ifdef PEP_CLOSE_RPM`.
2. **BugCheck `0x14E ("qpe0", P2=1)` (`HAL_clk_KraitDetectMuxConfig`):** Added `KraitMuxSetSel(Cpmr, 2, 0, MirrorLpl)` in `MpParkDxe.c` so `L2CPMR[3:0] == 1`.
3. **Instant 32.0s hardware reset without BSOD:** Isolated to `Clock_InitCPU` (`0x419696`) reading `0xF90C801C` for `eCPU == 4` (L2 cache, outside KPSS `0xF9000000..0xF90BFFFF` → TrustZone XPU bus abort). Fixed via `FIX #1 L2_NO_LDO_READ` (returns `0x70 = LDO_NONE` when `r4 == 4`).
4. **`FxPPM` not binding to `PEP0` + BugCheck `0x14E (P2=6)`:** Because `fxppm.sys` lives on `System32\drivers\` while patched `qcpep8974.sys` loads from `C:\EFIESP`, `FxPPM` initialized before `PEP0`. Fixed by appending `Scope(\_SB_.CPU0..3) { Name(_DEP, Package(0x1) { \_SB_.PEP0 }) }` and keeping `DisablePCE=0` (controls `PerformanceStatesSupported`).
5. **44s AXI hang + `0x7E`/`0xBE` BSOD in legacy PEP idle + Notification swipe loss:**
   - NOP `0x40d400` (`KEEP_MMNOC_AXI`), NOP `0x40d264`/`0x40d274` (`SKIP_MI4_SDFR`), NOP `0x4acaf2` (`SKIP_ICB_ARBITER`), and `IdleStateCount=0` / `CoordinatedIdleSupported=0` (`PURE_DVFS_WFI`).
   - **Critical DSDT v2 fix:** Removing `"\\_SB.GIO0"` from `PPMD -> PPCC` and appending `Device(PEP0)` **after** `base[36:]` prevents `PEP0` from intercepting `qcgpio8974` (`GIO0`) touch interrupts and preserves exact ACPI device indices (`CPU0=269, GIO0=1089, I2C2=1769, TSC1=1890`), restoring 100% smooth Action Center / Notification swipe gestures.
   - **Measured silicon results:** CPU0 drops `1574.4 → 576.0 MHz`, L2 `1036.8 → 729.6 MHz`, `VDD_APC 1000 → 775 mV` (`-225 mV`, ~40% dynamic $V^2$ reduction), TSENS CPU0 peak `-6.2 °C`, System Idle `94.8%`, GPU `0.04%`.

## 2. Display & GPU (`S6E3FA3` AMOLED + Adreno 330)
- **Live-Tile red-dot artifacts:** Disabled Xiaomi Mi 4 LCD `DSPP0_OP_MODE` (`0x00130000 -> 0x00000000`, `IGC_LUT + PA_EN`) + flushed `CTL0_FLUSH` bit 13 for pure AMOLED passthrough.
- **Screen tearing:** Muxed `TLMM GPIO 12` (`0xFD5110C0 = 0x05`, `MDP_VSYNC_P`) and locked `PP0` to Samsung `S6E3FA3`'s real 60.00 Hz hardware TE pulse.
- **AMOLED Sleep-In (`DCS 0x28/0x10`):** On screen lock (`brightness == 0`), sends `DCS 0x28` (Display Off) + `DCS 0x10` (Sleep In) and disables `PP0_TEAR_CHECK_EN` / `MDP_INTR_EN` (`0x1100`) for zero display interrupts while locked; cleanly sends `DCS 0x11` + `0x51` + `0x29` on wake.

## 3. Wi-Fi `WCN3680B` & TrustZone `PIL_START`
- **TrustZone `SMC 0x805` instant reset:** Disassembly of OnePlus X `tz.img` proved `tzbsp_pil_auth_reset_ns` accesses Crypto Engine 1 (`0xFD41A000`) for hardware SHA-256 verification. Enabling `CE1` clocks in `MSM8974PkgDxe.c` solved `PIL_START = 0`.
- **Packet-#20 outbound TX deadlock ("No Internet"):** `qcwlan8974.sys` `0x4a255e` (`ol_tx_queue_addba_check`) unconditionally paused the TX queue on packet #20 waiting for `WLAN_HAL_DEL_BA_IND` (absent in OnePlus X `CNSS.PR.1.4.1`). A single 4-byte NOP (`0x4a255e -> nop; nop`) restored full-speed 1–3 ms Internet with 0% packet loss.
- **Per-device `DPP` (`p29`) provisioning:** `WLAN.PROVISION` (`27 B`: `01 00 04` + 4 MACs) and `BT.PROVISION` (`8 B`: `01 00` + 6-byte big-endian BD_ADDR) are dynamically extracted from each target device's own `persist (p14)` (`bt_nv.bin` / `wlan_mac.bin`) at install time.

## 4. Clean `15254.603` Pre-OOBE Packaging Invariant
- Unlike `10586`, `15254.603`'s `AccountProvSvc` does **not** recreate capability groups dynamically. When resetting `MainOS` to Pre-OOBE for public distribution (`driver-patches/patches/patch_mainos_oobe.py`), `SAM`, `SECURITY`, `BootstrapData`, `ServiceAccounts`, and `Lsa\*` **must remain matched and untouched** while resetting `BootPrep`, `OOBE`, `ProfileList\S-1-5-21-*`, and user caches.
