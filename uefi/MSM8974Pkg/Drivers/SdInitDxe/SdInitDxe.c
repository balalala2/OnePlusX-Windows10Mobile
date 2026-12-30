/** @file
  SdInitDxe: bring up the OnePlus X microSD slot (SDC2) for Windows.

  Values from kernel_oneplus_onyx arch/arm/boot/dts/msm8974-mtp.dtsi (&sdhc_2, used by all 15055 DTBs):
    vdd-supply  = PM8941 L21 2.95 V, vdd-io-supply = PM8941 L13 (1.8-2.95 V, 2.95 V for SD default speed)
    sdcard_2p95_en = MSM GPIO 64 (OEM load switch), cd-gpios = MSM GPIO 62
    qcom,pad-pull-on = <NP PU PU> (clk cmd data), qcom,pad-drv-on = <16mA 10mA 10mA> (later override)
  Controller init mirrors LK sdhci_msm_init() for slot 1 (SdhciMMCHSDxe/sdhci_msm.c).
  Clocks: clock-8974.c SDCC2_APPS_CMD_RCGR 0x510, SDCC2_APPS_CBCR 0x504, SDCC2_AHB_CBCR 0x508;
  the RCG is copied from SDC1 (already running for eMMC, which Windows drives fine without PEP).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/LKEnvLib.h>
#include <Protocol/QcomPm8x41.h>

#define PM8x41_LDO13_BASE     0x14C00         // PM8941 LDOn = 0x14000 + (n-1)*0x100 (pm8x41.h: LDO12 0x14B00, LDO22 0x15500)
#define PM8x41_LDO21_BASE     0x15400
#define GCC_BASE              0xFC400000UL
#define SDCC1_APPS_CMD_RCGR   0x04D0          // +4 CFG, +8 M, +0xC N, +0x10 D
#define SDCC2_APPS_CMD_RCGR   0x0510
#define SDCC2_APPS_CBCR       0x0504
#define SDCC2_AHB_CBCR        0x0508

#define TLMM_BASE             0xFD510000UL
#define TLMM_GPIO_CFG(n)      (TLMM_BASE + 0x1000 + (n) * 0x10)
#define TLMM_GPIO_INOUT(n)    (TLMM_BASE + 0x1004 + (n) * 0x10)
#define SDC2_HDRV_PULL_CTL    (TLMM_BASE + 0x2048)

#define SDC2_CORE             0xF98A4000UL    // "core_mem" (MCI / PWRCTL)
#define SDC2_HC               0xF98A4900UL    // "hc_mem" (standard SDHCI)
#define MCI_HC_MODE           0x78
#define MCI_VERSION           0x50
#define PWRCTL_STATUS         0xDC
#define PWRCTL_CLEAR          0xE4
#define PWRCTL_CTL            0xE8
#define HC_VENDOR_FUNC        0x10C
#define HC_VENDOR_CAPS0       0x11C
#define SDHCI_CAPS1           0x40
#define SDHCI_RESET           0x2F
#define SDHCI_3_0_VOL_MASK    0x02000000

STATIC VOID
BranchOn (UINTN Cbcr)
{
  UINTN i;
  MmioOr32 (GCC_BASE + Cbcr, BIT0);
  for (i = 0; i < 500 && (MmioRead32 (GCC_BASE + Cbcr) & BIT31); i++) {
    MicroSecondDelay (1);
  }
}

EFI_STATUS
EFIAPI
SdInitDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  QCOM_PM8X41_PROTOCOL  *Pm = NULL;
  struct pm8x41_ldo     L21 = LDO (PM8x41_LDO21_BASE, PLDO_TYPE);
  struct pm8x41_ldo     L13 = LDO (PM8x41_LDO13_BASE, PLDO_TYPE);
  UINT32                Reg, Ver, Caps;
  UINTN                 i;

  // 1. Card + I/O rails (2.95 V), then the OEM load switch on GPIO 64.
  if (EFI_ERROR (gBS->LocateProtocol (&gQcomPm8x41ProtocolGuid, NULL, (VOID **)&Pm)) || (Pm == NULL)) {
    DEBUG ((DEBUG_ERROR, "SdInit: PM8x41 protocol missing, abort\n"));
    return EFI_SUCCESS;
  }
  Pm->pm8x41_ldo_set_voltage (&L13, 2950000);
  Pm->pm8x41_ldo_control (&L13, 1);
  Pm->pm8x41_ldo_set_voltage (&L21, 2950000);
  Pm->pm8x41_ldo_control (&L21, 1);
  MicroSecondDelay (5000);

  MmioWrite32 (TLMM_GPIO_CFG (64), BIT9 | (1 << 6));      // FUNC_0, OE, 4 mA, no pull
  MmioWrite32 (TLMM_GPIO_INOUT (64), BIT1);               // drive high
  MmioWrite32 (TLMM_GPIO_CFG (62), (0 << 6) | 1);         // card detect: FUNC_0 input, 2 mA, pull-down (cd is active-high on onyx)

  // 2. SDC2 pads: drive clk 16 mA, cmd/data 10 mA; pull clk none, cmd/data up.
  Reg  = MmioRead32 (SDC2_HDRV_PULL_CTL);
  Reg &= ~((0x7 << 0) | (0x7 << 3) | (0x7 << 6) | (0x3 << 9) | (0x3 << 11) | (0x3 << 13));
  Reg |= (4 << 0) | (4 << 3) | (7 << 6) | (3 << 9) | (3 << 11) | (0 << 13);
  MmioWrite32 (SDC2_HDRV_PULL_CTL, Reg);

  // 3. Clocks: AHB, then apps RCG copied from SDC1, then apps branch.
  BranchOn (SDCC2_AHB_CBCR);
  for (i = 0x04; i <= 0x10; i += 4) {
    MmioWrite32 (GCC_BASE + SDCC2_APPS_CMD_RCGR + i, MmioRead32 (GCC_BASE + SDCC1_APPS_CMD_RCGR + i));
  }
  MmioOr32 (GCC_BASE + SDCC2_APPS_CMD_RCGR, BIT0);
  for (i = 0; i < 500 && (MmioRead32 (GCC_BASE + SDCC2_APPS_CMD_RCGR) & BIT0); i++) {
    MicroSecondDelay (1);
  }
  BranchOn (SDCC2_APPS_CBCR);
  ArmDataSynchronizationBarrier ();
  if ((MmioRead32 (GCC_BASE + SDCC2_APPS_CBCR) | MmioRead32 (GCC_BASE + SDCC2_AHB_CBCR)) & BIT31) {
    DEBUG ((DEBUG_ERROR, "SdInit: SDC2 clock still OFF (apps %08x ahb %08x), NOT touching controller\n",
            MmioRead32 (GCC_BASE + SDCC2_APPS_CBCR), MmioRead32 (GCC_BASE + SDCC2_AHB_CBCR)));
    MicroSecondDelay (5000000);
    return EFI_SUCCESS;
  }

  // 4. Controller: SDHCI mode, FF_CLK_SW_RST_DIS, reset, clear stale PWRCTL, advertise 3.0 V.
  MmioWrite32 (SDC2_HC + HC_VENDOR_FUNC, 0xA1C);
  MmioOr32 (SDC2_CORE + MCI_HC_MODE, BIT0 | BIT13);
  MmioWrite8 (SDC2_HC + SDHCI_RESET, BIT0);
  for (i = 0; i < 1000 && (MmioRead8 (SDC2_HC + SDHCI_RESET) & BIT0); i++) {
    MicroSecondDelay (10);
  }
  Reg = MmioRead32 (SDC2_CORE + PWRCTL_STATUS);
  MmioWrite32 (SDC2_CORE + PWRCTL_CLEAR, Reg);
  if (Reg & (BIT0 | BIT1)) MmioOr32 (SDC2_CORE + PWRCTL_CTL, BIT0);   // bus on/off ack
  if (Reg & (BIT2 | BIT3)) MmioOr32 (SDC2_CORE + PWRCTL_CTL, BIT2);   // io sig ack

  Ver = MmioRead32 (SDC2_CORE + MCI_VERSION);
  if (((Ver >> 28) >= 1) && ((Ver & 0xFF) != 0x11) && ((Ver & 0xFF) != 0x12)) {
    Caps = MmioRead32 (SDC2_HC + SDHCI_CAPS1);
    MmioWrite32 (SDC2_HC + HC_VENDOR_CAPS0, Caps | SDHCI_3_0_VOL_MASK);
  }

  DEBUG ((DEBUG_INIT, "SdInit: SDC2 ver %08x caps %08x rcgr cfg %08x apps %08x cd(GPIO62)=%u pwrctl %x\n",
          Ver, MmioRead32 (SDC2_HC + SDHCI_CAPS1), MmioRead32 (GCC_BASE + SDCC2_APPS_CMD_RCGR + 4),
          MmioRead32 (GCC_BASE + SDCC2_APPS_CBCR), MmioRead32 (TLMM_GPIO_INOUT (62)) & 1, Reg));
  MicroSecondDelay (5000000);
  return EFI_SUCCESS;
}
