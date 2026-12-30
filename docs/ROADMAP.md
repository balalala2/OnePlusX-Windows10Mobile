# Roadmap & Open Community Tasks

Contributions and PRs are welcome! Below are the remaining hardware features with exact silicon-verified status so contributors can jump straight in without repeating earlier investigation.

---

## 1. Rear Camera — 13 MP Samsung `S5K3M2` (90% Complete!)
- **What is already verified LIVE on hardware:**
  - All 4 CSI clock domains (`CSI0..3` RCG + PHY timers + AHB/PHY/RDI/PIX CBCR) enabled in `MSM8974PkgDxe.c` (`#ifdef CAM1_REAR`), completely eliminating error `0xC00D3704` (`ISPIF_CMD_ID_RESET` IRQ `0x57` + `VFE_CMD_ID_RESET` IRQ `0x59` both pass!).
  - `qccamrearsensor` patched for OnePlus X `S5K3M2` on `CSIPHY0`/`CSID0` (including fixing Mi 4's hardcoded `movs r3, #2` at `0x412ca0`/`0x412de2` in `CAMSSCSI_Enable/Disable`).
  - **290 live 30 FPS frames** (`VFE_MSG_ID_SOF`) flow end-to-end across `S5K3M2 (4-lane MIPI) → CSIPHY0 → CAMSS_TOP → CSID0 → ISPIF → VFE0`!
  - `CSID0` (`0xFDA08000`) has 0 ECC/CRC/FIFO errors (`CID0 = 0x2B` RAW10); `MMU1_CB0` (`0xFDA44000`) has Stage-1 enabled (`SCTLR = 0x61`) and `CB0_FSR = 0x00000000` (zero SMMU faults).
- **Exact next debugging step:**
  - `VFE0` receives `SOF` with `CAMIF_FRAME_CONFIG = 0x061804E2` (`1560 × 1250`, half-width Dual-VFE split of `2104 × 1560`), and `ISPIF_VFE0_CTRL_0 (0xFDA0A200) = 0xC0` (`PIX0 HORIZONTAL CROP ENABLED`), while `VFE0_CAMIF_STATUS` stays at `LINE=0, PIXEL=0`.
  - Inspect `ISPIF_VFE0_PIX_0_CROP` (`0xFDA0A278`), `LINE_WIDTH` (`0xFDA0A288`), `OUTPUT_SEL` (`0xFDA0A28C`), and `VFE1` (`0xFDA0A448`/`0xFDA0A454`) — either fix Dual-VFE `VFE1` enablement/sync or force Single-VFE full-width (`2104 × 1560`, crop disabled) in `qccamisp8974`.

## 2. PM8941 Haptics / Vibration (`qpnp-vibrator`)
- **Verified live on hardware:** OnePlus X uses `PM8941 qpnp-vibrator` (`SID=1, PPID=0xC0`, `QPNP_VIB_VTG_CTL=0xC041=0x1F` 3100 mV, `QPNP_VIB_EN_CTL=0xC046=0x80/0x00`; no `isa1200`).
- **Next step:** Remove `PEP0` from `HWN1._DEP` (keep only `SPMI` & `PILC`) and verify `qchwnhaptics_pm8941.sys` live buzz + clean production build.

## 3. VoLTE 4G (IMS)
- **Current status:** SIM1 4G LTE data & SMS work reliably via `qcremotefs8974` + `AMSS`/`DMUX`/`QMUX`.
- **Next step:** Isolate `QCrevrmnet` (`ACPI\QCOM2498`) vs `linklocal` (`0xBE` BSOD root cause), then enable `IMSDATAsvc` / `IMSQMIsvc` / `RTPSvc` and carrier IMS provisioning.

## 4. Front Camera (`OV8858` 8 MP) & Alert Slider
- After Rear Camera `S5K3M2` outputs live preview & stills, apply the same `CSIPHY`/`CSID`/`VFE` bring-up flow to the front OmniVision `OV8858` sensor and map the 3-position Alert Slider GPIO interrupts.
