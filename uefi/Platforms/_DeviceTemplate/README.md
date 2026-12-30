# Device Template for Porting to Other Snapdragon 801 (MSM8974 / MSM8974PRO) Phones

To port this UEFI and Windows 10 Mobile stack to another MSM8974 device (e.g., OnePlus One `bacon`, Sony Xperia Z2/Z3, LG G3, Nexus 5, Samsung Galaxy S5):

1. **Duplicate `uefi/Platforms/OnePlusX/`** to `uefi/Platforms/<YourDevice>/` and rename `OnePlusXPkg.dsc` / `.fdf` to `<YourDevice>Pkg.dsc` / `.fdf`.
2. **Verify `DeviceMemoryMap.h`** against your stock Linux DTB (`reserved-memory` & `memory@0`):
   - Match your RAM banks (2 GB vs 3 GB LPDDR3) and PIL carveouts (`0x05A00000..0x0FA00000` for ADSP/Modem/WCNSS/SMEM).
   - Match your LK splash framebuffer address (`PcdMipiFrameBufferAddress`) and panel resolution (`1080x1920`, `720x1280`, etc.).
3. **Update `MSM8974PkgDxe.c`** for board-specific rails & peripherals:
   - Display panel power/TE GPIO (`GPIO 12` `MDP_VSYNC_P` on OnePlus X).
   - Touch controller power rail & I2C bus (`PM8941 LDO22` 3.0V + `I2C2` on OnePlus X).
   - Audio SmartPA / codec rails (`tfa9890` + `WCD9320` on OnePlus X).
   - WCN3680B / Wi-Fi regulators (`L6/L11/L12/L19`) & `CE1` crypto clocks for TrustZone `PIL_START`.
4. **Update ACPI DSDT (`acpi/`)**:
   - Adjust `TSC1` (touch HID, I2C resource, GPIO interrupt), `ALSL` (ambient light sensor), and `BTN0` (hardware keys).
   - Keep `Device(PEP0)` appended **after** all base devices and keep `GIO0` **out** of `PPMD -> PPCC` so `PEP0` never interferes with GPIO touch interrupts!
5. **Create an installer profile** in `installer/scripts/device_profiles/<your_device>.json` matching your stock `p1..pN` safe partitions and `system`/`userdata` start LBA.

See [`docs/PORTING_GUIDE_MSM8974.md`](../../../docs/PORTING_GUIDE_MSM8974.md) for the complete step-by-step porting guide.
