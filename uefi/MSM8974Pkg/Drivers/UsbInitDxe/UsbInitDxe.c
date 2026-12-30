/** @file
  UsbInitDxe: clock up the MSM8974 USB3 (Synopsys DWC3) block for Windows.

  On Qualcomm's WP firmware (Mi 4 LTE, Lumia 930) these clocks are voted by
  PEP (qcpep8974). We have no PEP yet, so without this the first DWC3 register
  access from ufxsynopsys stalls the bus and the watchdog resets the phone
  (docs/phaseB_triage_c12.md §2).

  Registers/frequencies: kernel_oneplus_onyx arch/arm/mach-msm/clock-8974.c
    "msm_dwc3": core_clk  = gcc_usb30_master_clk   (RCGR 0x3D4, 125 MHz = GPLL0 * 5/24, CBCR 0x3C8)
                utmi_clk  = gcc_usb30_mock_utmi_clk (RCGR 0x3E8, 60 MHz = GPLL0 / 10,   CBCR 0x3D0)
                iface_clk = gcc_sys_noc_usb3_axi_clk (CBCR 0x108)
                sleep_clk = gcc_usb30_sleep_clk     (CBCR 0x3CC)
                sleep_a   = gcc_usb2a_phy_sleep_clk (CBCR 0x4AC)
  GPLL0 = 600 MHz, source select 1.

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

#ifndef USBINIT_PROBE_CORE
#define USBINIT_PROBE_CORE  1
#endif

#define GCC_BASE                  0xFC400000UL
#define SYS_NOC_USB3_AXI_CBCR     0x0108
#define USB30_MASTER_CBCR         0x03C8
#define USB30_SLEEP_CBCR          0x03CC
#define USB30_MOCK_UTMI_CBCR      0x03D0
#define USB30_MASTER_CMD_RCGR     0x03D4      // +4 CFG, +8 M, +0xC N, +0x10 D
#define USB30_MOCK_UTMI_CMD_RCGR  0x03E8      // +4 CFG
#define USB2A_PHY_SLEEP_CBCR      0x04AC

#define CBCR_ENABLE               BIT0
#define CBCR_CLK_OFF              BIT31
#define RCGR_UPDATE               BIT0
#define RCGR_ROOT_EN              BIT1
#define CFG_SRC_GPLL0             (1U << 8)
#define CFG_MODE_DUAL_EDGE        (2U << 12)

#define DWC3_BASE                 0xF9200000UL
#define DWC3_GSNPSID              0xC120

// QSCRATCH (kernel dwc3-msm.c, QSCRATCH_REG_OFFSET 0xF8800)
#define QSCR                      (DWC3_BASE + 0x000F8800)
#define QSCR_GENERAL_CFG          0x08
#define QSCR_HS_PHY_CTRL          0x10
#define QSCR_PARAM_OVERRIDE_X     0x14
#define QSCR_CGCTL                0x28
#define QSCR_SS_PHY_CTRL          0x30

// TCSR: "Enable USB3 on the primary USB port" (dwc3-msm.c probe, reg <0xfd4ab000 0x4>)
#define TCSR_USB_PHY_SEL          0xFD4AB000UL

// onyx DT: qcom,dwc-hsphy-init = <0x00D0D1A7>
#define ONYX_HSPHY_INIT           0x00D0D1A7

STATIC
BOOLEAN
RcgUpdate (
  IN UINTN  CmdRcgr
  )
{
  UINTN  i;

  MmioOr32 (GCC_BASE + CmdRcgr, RCGR_UPDATE);
  for (i = 0; i < 500; i++) {
    if ((MmioRead32 (GCC_BASE + CmdRcgr) & RCGR_UPDATE) == 0) {
      return TRUE;
    }

    MicroSecondDelay (1);
  }

  return FALSE;
}

STATIC
UINT32
BranchEnable (
  IN UINTN  Cbcr
  )
{
  UINTN  i;

  MmioOr32 (GCC_BASE + Cbcr, CBCR_ENABLE);
  for (i = 0; i < 500; i++) {
    if ((MmioRead32 (GCC_BASE + Cbcr) & CBCR_CLK_OFF) == 0) {
      break;
    }

    MicroSecondDelay (1);
  }

  return MmioRead32 (GCC_BASE + Cbcr);
}

EFI_STATUS
EFIAPI
UsbInitDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32   Axi, Master, Utmi, Sleep, PhySleep;
  BOOLEAN  MOk, UOk;

  // Bus interface first, so the core sits behind a clocked NoC port.
  Axi = BranchEnable (SYS_NOC_USB3_AXI_CBCR);

  // usb30_master_clk_src = 125 MHz: GPLL0 (600 MHz), pre-div 1, M/N = 5/24 (kernel F(125000000, gpll0, 1, 5, 24))
  MmioWrite32 (GCC_BASE + USB30_MASTER_CMD_RCGR + 0x08, 5);                 // M
  MmioWrite32 (GCC_BASE + USB30_MASTER_CMD_RCGR + 0x0C, ~(UINT32)(24 - 5)); // N = ~(n - m)
  MmioWrite32 (GCC_BASE + USB30_MASTER_CMD_RCGR + 0x10, ~(UINT32)24);       // D = ~n
  MmioWrite32 (GCC_BASE + USB30_MASTER_CMD_RCGR + 0x04, CFG_MODE_DUAL_EDGE | CFG_SRC_GPLL0 | (2 * 1 - 1));
  MOk    = RcgUpdate (USB30_MASTER_CMD_RCGR);
  Master = BranchEnable (USB30_MASTER_CBCR);

  // usb30_mock_utmi_clk_src = 60 MHz: GPLL0 / 10, no M/N
  MmioWrite32 (GCC_BASE + USB30_MOCK_UTMI_CMD_RCGR + 0x04, CFG_SRC_GPLL0 | (2 * 10 - 1));
  UOk  = RcgUpdate (USB30_MOCK_UTMI_CMD_RCGR);
  Utmi = BranchEnable (USB30_MOCK_UTMI_CBCR);

  Sleep    = BranchEnable (USB30_SLEEP_CBCR);
  PhySleep = BranchEnable (USB2A_PHY_SLEEP_CBCR);
  ArmDataSynchronizationBarrier ();

  DEBUG ((
    DEBUG_INIT,
    "UsbInit: AXI %08x MASTER %08x(rcg %a) UTMI %08x(rcg %a) SLEEP %08x PHYSLP %08x\n",
    Axi, Master, MOk ? "ok" : "TIMEOUT", Utmi, UOk ? "ok" : "TIMEOUT", Sleep, PhySleep
    ));

  if (((Axi | Master | Utmi) & CBCR_CLK_OFF) != 0) {
    DEBUG ((DEBUG_ERROR, "UsbInit: a USB30 clock is still OFF, NOT touching DWC3\n"));
    MicroSecondDelay (5000000);
    return EFI_SUCCESS;
  }

 #if USBINIT_PROBE_CORE
  // If the clocks above are wrong this read hangs the bus (watchdog reset):
  // that alone tells us the clock set is incomplete.
  DEBUG ((DEBUG_INIT, "UsbInit: DWC3 GSNPSID = %08x (expect 5533xxxx)\n", MmioRead32 (DWC3_BASE + DWC3_GSNPSID)));
 #endif

  //
  // Port + PHY bring-up, same order as kernel_oneplus_onyx dwc3-msm.c:
  // probe (TCSR) -> dwc3_msm_qscratch_reg_init().
  //
  {
    QCOM_PM8X41_PROTOCOL  *Pm = NULL;
    UINT32                Ovr;

    if (!EFI_ERROR (gBS->LocateProtocol (&gQcomPm8x41ProtocolGuid, NULL, (VOID **)&Pm)) && (Pm != NULL)) {
      Pm->pm8x41_diff_clock_ctrl (1);   // SS PHY reference clock (LK clock_usb30_init)
    } else {
      DEBUG ((DEBUG_ERROR, "UsbInit: PM8x41 protocol missing, no diff clock\n"));
    }

    MmioWrite32 (TCSR_USB_PHY_SEL, 0x1);
    ArmDataSynchronizationBarrier ();

    MmioWrite32 (QSCR + QSCR_SS_PHY_CTRL, 0x10210002);   // ref_clk from pads
    MicroSecondDelay (30000);
    MmioWrite32 (QSCR + QSCR_SS_PHY_CTRL, 0x10210082);   // assert SSPHY reset
    MicroSecondDelay (2200);
    MmioWrite32 (QSCR + QSCR_SS_PHY_CTRL, 0x10210002);   // de-assert
    MicroSecondDelay (2200);
    MmioWrite32 (QSCR + QSCR_SS_PHY_CTRL, 0x11210102);   // ref clk for HS mode
    MicroSecondDelay (2200);
    MmioWrite32 (QSCR + QSCR_HS_PHY_CTRL, 0x05220BB2);   // UTMI clk, clamp HVINTs, no retention
    MicroSecondDelay (2200);
    MmioWrite32 (QSCR + QSCR_GENERAL_CFG, 0x4);          // XHCI_REV = 1.0
    Ovr = MmioRead32 (QSCR + QSCR_PARAM_OVERRIDE_X);
    MmioWrite32 (QSCR + QSCR_PARAM_OVERRIDE_X, (Ovr & ~0x03FFFFFFU) | (ONYX_HSPHY_INIT & 0x03FFFFFF));
    MmioOr32 (QSCR + QSCR_CGCTL, 0x18);                  // RAM master clocks for BAM
    ArmDataSynchronizationBarrier ();

    DEBUG ((
      DEBUG_INIT,
      "UsbInit: TCSR %x SS_PHY %08x HS_PHY %08x OVR %08x CGCTL %08x\n",
      MmioRead32 (TCSR_USB_PHY_SEL),
      MmioRead32 (QSCR + QSCR_SS_PHY_CTRL),
      MmioRead32 (QSCR + QSCR_HS_PHY_CTRL),
      MmioRead32 (QSCR + QSCR_PARAM_OVERRIDE_X),
      MmioRead32 (QSCR + QSCR_CGCTL)
      ));
  }

  MicroSecondDelay (5000000);           // keep the result on screen
  return EFI_SUCCESS;
}
