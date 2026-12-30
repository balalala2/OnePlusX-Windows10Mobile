/** @file
  MpParkDxe: OnePlus X (onyx, MSM8974PRO, Krait) secondary-core bring-up for
  Windows 10 Mobile via ARM Parking Protocol v1.

  What it does, once, at DXE dispatch:
    1. Copy ParkStart..ParkEnd (ParkAsm.S) to PARK_CODE_BASE (0x00300000).
    2. Initialise mailboxes 0..3 at 0x00301000 + n*0x1000 (ProcessorId = ~0).
    3. Legacy SCM call SVC_BOOT/SET_ADDR: TZ cold-boots CPU1..3 at PARK_CODE_BASE.
    4. Power each AP up exactly like the onyx 3.4 kernel does at early boot:
         secondary_cpu_hs_init()     (krait-regulator.c, kvreg == NULL path)
         msm8974_release_secondary() (platsmp.c)
    5. Wait for each AP's "alive" marker and print CNTFRQ/MPIDR.

  The MADT (madt.acp, 4 x GICC, ParkedAddress 0x301000..0x304000) is the same
  table Qualcomm's own WP firmware ships on Mi 4 LTE / Lumia 930.

  Sources (kernel_oneplus_onyx, arch/arm/mach-msm):
    platsmp.c        msm8974_boot_secondary / msm8974_release_secondary (ACC 0xF9088000)
    krait-regulator.c secondary_cpu_hs_init, MSM_MDD_BASE_PHYS 0xF908A800,
                     MSM_L2_SAW_PHYS 0xF9012000, GCC_BASE 0xF9011000 (+0xFD0 VERSION)
    scm-boot.c/.h    scm_set_boot_addr(addr, flags), SCM_FLAG_COLDBOOT_CPU1/2/3 = 0x01/0x08/0x20
    scm.c            command buffer layout, smc(r0=1, r1=&context, r2=phys(cmd))

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#ifndef MPPARK_HOLD_US
#define MPPARK_HOLD_US  100000
#endif

#ifndef MPPARK_CORE_MASK
#define MPPARK_CORE_MASK  0xE
#endif

//
// Memory layout (inside the reserved "MPPark Code" window 0x00300000..0x0033FFFF)
//
#define PARK_CODE_BASE       0x00300000UL
#define PARK_CODE_MAX        SIZE_4KB
#define PARK_MBOX_BASE       0x00301000UL
#define PARK_MBOX(n)         (PARK_MBOX_BASE + (UINTN)(n) * SIZE_4KB)
#define PARK_NUM_CPUS        4

#define MBOX_PROCESSOR_ID    0x000
#define MBOX_JUMP_ADDRESS    0x008
#define MBOX_FW_ALIVE        0x800
#define MBOX_FW_CNTFRQ       0x804
#define MBOX_FW_MPIDR        0x808
#define MBOX_FW_HEARTBEAT    0x80C
#define ALIVE_MAGIC(n)       (0xA11FE000U | (UINT32)(n))

//
// KPSS / Krait power registers (msm8974)
//
#define KPSS_ACC_BASE        0xF9088000UL        // per CPU: + n * 0x10000
#define KPSS_ACC(n)          (KPSS_ACC_BASE + (UINTN)(n) * 0x10000)
#define CPU_PWR_CTL          0x04
#define APC_PWR_GATE_CTL     0x14
#define APC_PWR_GATE_MODE    0x1C
#define APC_PWR_GATE_DLY     0x20

#define MDD_BASE             0xF908A800UL        // per CPU: + n * 0x10000
#define MDD(n)               (MDD_BASE + (UINTN)(n) * 0x10000)
#define MDD_CONFIG_CTL       0x00
#define MDD_MODE             0x10

#define KPSS_GCC_BASE        0xF9011000UL
#define KPSS_VERSION_REG     (KPSS_GCC_BASE + 0xFD0)
#define KPSS_VERSION_2P0     0x20000000U

#define L2_SAW_BASE          0xF9012000UL
#define L2_SAW_PMIC_STS      0x14
#define L2_SAW_RST           0x18
#define L2_SAW_VCTL_PHASES   0x1C
#define L2_SAW_AVS_CTL       0x20
#define L2_SAW_SPM_CTL       0x30
#define VDD_APC_1000MV_SETPT 200U        // 1.000 V / 5 mV = 0xC8 (+60mV margin over 940mV worst-case PVS0 @ 1574.4 MHz)
#define TURBO_CPU_L          82U         // 82 * 19.2 MHz = 1574.4 MHz (+64% over 960 MHz, High VCO)
#define TURBO_L2_L           54U         // 54 * 19.2 MHz = 1036.8 MHz (+42% over 729.6 MHz, Low VCO, VDD_CX NORMAL)
#define KRAIT_CPMR_L2        0x0500U

//
// Krait HFPLL & L2CPMR clock registers (clock-krait.c / clock-krait-8974.c / msm8974.dtsi)
//
#define HFPLL_L2_BASE        0xF9016000UL
#define HFPLL_CPU_BASE(n)    (0xF908A000UL + (UINTN)(n) * 0x10000UL)
#define HFPLL_MODE           0x00
#define HFPLL_L_VAL          0x04
#define HFPLL_M_VAL          0x08
#define HFPLL_N_VAL          0x0C
#define HFPLL_USER_VAL       0x10
#define HFPLL_CONFIG_VAL     0x14
#define HFPLL_STATUS         0x1C
#define HFPLL_LOCK_BIT       BIT16
#define HFPLL_CFG_DEFAULT    0x04D0405DU
#define HFPLL_USER_BASE      0x00000008U
#define HFPLL_USER_VCO_HIGH  0x00100000U
#define HFPLL_LOW_VCO_MAX_L  65U         // 65 * 19.2 MHz = 1248.0 MHz
#define HFPLL_MIN_SAFE_L     28U         // 537.6 MHz (clock-krait-8974.c min_rate)
#define HFPLL_CAP_SAFE_L     90U         // 1728.0 MHz absolute ceiling
#define KRAIT_CPMR_CPU(n)    (0x4501U + (UINT32)(n) * 0x1000U)
#define GCC_GPLL0_ENA_VOTE   0xFC401480UL
#define GCC_GPLL0_STATUS     0xFC40001CUL

// APC_PWR_GATE_CTL fields (krait-regulator.c)
#define BHS_CNT_DEFAULT      64
#define BHS_CNT_SHIFT        24
#define LDO_PWR_DWN_MASK     (0x3FU << 16)
#define CLK_SRC_DEFAULT      0
#define CLK_SRC_SEL_SHIFT    15
#define LDO_BYP_MASK         (0x3FU << 8)
#define BHS_SEG_EN_DEFAULT   0x3F
#define BHS_SEG_EN_SHIFT     1
#define BHS_EN_MASK          BIT0

//
// Legacy (pre-SMCCC) Qualcomm SCM
//
#define SCM_SVC_BOOT              0x1
#define SCM_BOOT_ADDR             0x1
#define SCM_FLAG_COLDBOOT_CPU1    0x01
#define SCM_FLAG_COLDBOOT_CPU2    0x08
#define SCM_FLAG_COLDBOOT_CPU3    0x20
#define SCM_INTERRUPTED           1

#pragma pack(1)
typedef struct {
  // struct scm_command
  UINT32    Len;
  UINT32    BufOffset;
  UINT32    RespHdrOffset;
  UINT32    Id;
  // command buffer: scm_set_boot_addr { flags; addr; }
  UINT32    Flags;
  UINT32    Addr;
  // struct scm_response
  UINT32    RspLen;
  UINT32    RspBufOffset;
  UINT32    RspIsComplete;
} SCM_BOOT_ADDR_CMD;
#pragma pack()

extern UINT8  ParkStart[];
extern UINT8  ParkEnd[];

STATIC CONST UINT32  mColdBootFlag[PARK_NUM_CPUS] = {
  0, SCM_FLAG_COLDBOOT_CPU1, SCM_FLAG_COLDBOOT_CPU2, SCM_FLAG_COLDBOOT_CPU3
};

STATIC
UINT32
ReadCntFrq (
  VOID
  )
{
  UINT32  Val;

  __asm__ volatile ("mrc p15, 0, %0, c14, c0, 0" : "=r" (Val));
  return Val;
}

STATIC
UINT32
ScmSmc (
  IN UINT32  CmdPhys
  )
{
  UINT32  ContextId;
  UINT32  Ret;

  do {
    register UINT32  R0 __asm__ ("r0") = 1;
    register UINT32  R1 __asm__ ("r1") = (UINT32)(UINTN)&ContextId;
    register UINT32  R2 __asm__ ("r2") = CmdPhys;

    __asm__ volatile (
      ".arch_extension sec\n\t"
      "smc #0"
      : "+r" (R0)
      : "r" (R1), "r" (R2)
      : "r3", "memory", "cc"
      );
    Ret = R0;
  } while (Ret == SCM_INTERRUPTED);

  return Ret;
}

STATIC
EFI_STATUS
ScmSetBootAddr (
  IN  UINT32  Addr,
  IN  UINT32  Flags,
  OUT INT32   *TzRet
  )
{
  SCM_BOOT_ADDR_CMD  *Cmd;
  UINT32             Ret;
  UINTN              Spin;

  Cmd = AllocatePages (1);       // identity mapped, < 4 GiB
  if (Cmd == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  ZeroMem (Cmd, SIZE_4KB);
  Cmd->Len           = sizeof (SCM_BOOT_ADDR_CMD);
  Cmd->BufOffset     = 16;                       // offsetof(scm_command, buf)
  Cmd->RespHdrOffset = 16 + 8;                   // buf_offset + cmd_len
  Cmd->Id            = (SCM_SVC_BOOT << 10) | SCM_BOOT_ADDR;
  Cmd->Flags         = Flags;
  Cmd->Addr          = Addr;

  WriteBackDataCacheRange (Cmd, SIZE_4KB);
  ArmDataSynchronizationBarrier ();

  Ret    = ScmSmc ((UINT32)(UINTN)Cmd);
  *TzRet = (INT32)Ret;

  if (Ret == 0) {
    // Same as scm_call_common(): wait for the response "is_complete" flag.
    for (Spin = 0; Spin < 100000; Spin++) {
      InvalidateDataCacheRange (&Cmd->RspLen, 3 * sizeof (UINT32));
      if (MmioRead32 ((UINTN)&Cmd->RspIsComplete) != 0) {
        break;
      }
    }

    if (Cmd->RspIsComplete == 0) {
      DEBUG ((DEBUG_INIT, "MpPark: SCM response not complete (len=%u off=%u)\n", Cmd->RspLen, Cmd->RspBufOffset));
    }
  }

  FreePages (Cmd, 1);
  return (Ret == 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
VOID
AccWrite (
  IN UINTN   Addr,
  IN UINT32  Val
  )
{
  MmioWrite32 (Addr, Val);
  ArmDataSynchronizationBarrier ();
}

//
// krait-regulator.c: secondary_cpu_hs_init(), kvreg == NULL path (regulator
// driver not probed yet), which is what runs when the kernel boots the APs.
//
STATIC
VOID
SecondaryCpuHsInit (
  IN UINTN   Cpu,
  IN UINT32  KpssVersion
  )
{
  UINTN   Acc = KPSS_ACC (Cpu);
  UINT32  Reg;

  // BHS on, LDO bypass off, LDO powered down
  Reg = ((UINT32)BHS_CNT_DEFAULT << BHS_CNT_SHIFT) | LDO_PWR_DWN_MASK |
        ((UINT32)CLK_SRC_DEFAULT << CLK_SRC_SEL_SHIFT) | BHS_EN_MASK;
  AccWrite (Acc + APC_PWR_GATE_CTL, Reg);
  MicroSecondDelay (1);

  // BHS segments on
  Reg |= (UINT32)BHS_SEG_EN_DEFAULT << BHS_SEG_EN_SHIFT;
  AccWrite (Acc + APC_PWR_GATE_CTL, Reg);
  MicroSecondDelay (1);

  // LDO bypass: BHS supplies the core
  Reg |= LDO_BYP_MASK;
  AccWrite (Acc + APC_PWR_GATE_CTL, Reg);

  // MDD bandgap + enable
  MmioWrite32 (MDD (Cpu) + MDD_CONFIG_CTL, 0x00000190);
  MmioWrite32 (MDD (Cpu) + MDD_MODE, 0x00000002);

  if (KpssVersion > KPSS_VERSION_2P0) {
    MmioWrite32 (Acc + APC_PWR_GATE_DLY, 0x30430600);
    MmioWrite32 (Acc + APC_PWR_GATE_MODE, 0x00000021);
  }

  ArmDataSynchronizationBarrier ();
}

//
// platsmp.c: msm8974_release_secondary() after secondary_cpu_hs_init()
//
STATIC
VOID
ReleaseSecondary (
  IN UINTN  Cpu
  )
{
  UINTN  Acc = KPSS_ACC (Cpu);

  AccWrite (Acc + CPU_PWR_CTL, 0x021);   // COREPOR_RST | CLAMP
  MicroSecondDelay (2);
  AccWrite (Acc + CPU_PWR_CTL, 0x020);   // unclamp
  MicroSecondDelay (2);
  AccWrite (Acc + CPU_PWR_CTL, 0x000);   // release core reset
  AccWrite (Acc + CPU_PWR_CTL, 0x080);   // CORE_PWRD_UP
}

STATIC
BOOLEAN
WaitAlive (
  IN UINTN  Cpu
  )
{
  UINTN  Us;

  for (Us = 0; Us < 100000; Us += 100) {
    if (MmioRead32 (PARK_MBOX (Cpu) + MBOX_FW_ALIVE) == ALIVE_MAGIC (Cpu)) {
      return TRUE;
    }

    MicroSecondDelay (100);
  }

  return FALSE;
}

STATIC
UINT32
GetL2IndirectReg (
  IN UINT32  RegAddr
  )
{
  UINT32   Val;
  BOOLEAN  IntState;

  IntState = SaveAndDisableInterrupts ();
  __asm__ volatile (
    "mcr p15, 3, %1, c15, c0, 6\n\t"
    "isb\n\t"
    "mrc p15, 3, %0, c15, c0, 7\n\t"
    : "=r" (Val)
    : "r" (RegAddr)
    : "memory"
    );
  SetInterruptState (IntState);
  return Val;
}

STATIC
VOID
SetL2IndirectReg (
  IN UINT32  RegAddr,
  IN UINT32  Val
  )
{
  BOOLEAN  IntState;

  IntState = SaveAndDisableInterrupts ();
  ArmDataMemoryBarrier ();
  __asm__ volatile (
    "mcr p15, 3, %0, c15, c0, 6\n\t"
    "isb\n\t"
    "mcr p15, 3, %1, c15, c0, 7\n\t"
    "isb\n\t"
    :
    : "r" (RegAddr), "r" (Val)
    : "memory"
    );
  SetInterruptState (IntState);
}

//
// clock-krait.c: __kpss_mux_set_sel (MirrorLpl=TRUE for CPU0..3, FALSE for L2 0x500)
//
STATIC
VOID
KraitMuxSetSel (
  IN UINT32   Offset,
  IN UINT32   Shift,
  IN UINT32   Sel,
  IN BOOLEAN  MirrorLpl
  )
{
  UINT32   RegVal;
  BOOLEAN  IntState;

  IntState = SaveAndDisableInterrupts ();
  RegVal   = GetL2IndirectReg (Offset);
  RegVal  &= ~(0x3U << Shift);
  RegVal  |= (Sel & 0x3U) << Shift;
  if (MirrorLpl) {
    RegVal &= ~(0x3U << (Shift + 8));
    RegVal |= (Sel & 0x3U) << (Shift + 8);
  }

  SetL2IndirectReg (Offset, RegVal);
  SetInterruptState (IntState);
  ArmDataSynchronizationBarrier ();
  MicroSecondDelay (2);
}

//
// Safely raise ganged PM8841 S5-S8 (VDD_APC) via L2_SAW2 (0xF9012000) per onyx spm-v2.c.
// Verifies SPM_CTL and AVS_CTL are disabled before writing VCTL, and confirms hardware
// ACK on SAW2_PMIC_STS[7:0]. Returns TRUE iff confirmed >= TargetSetpt.
//
STATIC
BOOLEAN
Saw2RaiseVddApc (
  IN UINT32  TargetSetpt
  )
{
  UINT32  Cur;
  UINT32  AvsCtl;
  UINT32  SpmCtl;
  UINTN   Us;

  Cur = MmioRead32 (L2_SAW_BASE + L2_SAW_PMIC_STS) & 0xFFU;
  if (Cur >= TargetSetpt) {
    return TRUE;
  }

  AvsCtl = MmioRead32 (L2_SAW_BASE + L2_SAW_AVS_CTL);
  SpmCtl = MmioRead32 (L2_SAW_BASE + L2_SAW_SPM_CTL);
  if (((AvsCtl & BIT0) != 0) || ((SpmCtl & BIT0) != 0)) {
    return FALSE;
  }

  MmioWrite32 (L2_SAW_BASE + L2_SAW_RST, 1);
  ArmDataSynchronizationBarrier ();
  MmioWrite32 (L2_SAW_BASE + L2_SAW_VCTL_PHASES, TargetSetpt & 0xFFU); // port 0 = voltage setpoint
  ArmDataSynchronizationBarrier ();

  for (Us = 0; Us < 5000; Us += 10) {
    if ((MmioRead32 (L2_SAW_BASE + L2_SAW_PMIC_STS) & 0xFFU) == (TargetSetpt & 0xFFU)) {
      MicroSecondDelay (200); // allow ganged buck rail settling before clock raise
      return TRUE;
    }

    MicroSecondDelay (10);
  }

  return FALSE;
}

//
// Glitchlessly reprogram any Krait HFPLL (L2 or CPU0..3) via acpu_aux_clk (300 MHz).
// Matches onyx clock-krait.c / clock-krait-8974.c exactly.
//
STATIC
BOOLEAN
ReprogramKraitHfpll (
  IN UINTN    Base,
  IN UINT32   Cpmr,
  IN BOOLEAN  MirrorLpl,
  IN UINT32   TargetL,
  IN UINT32   TargetCfg
  )
{
  UINT32   UserVal;
  UINTN    Us;
  BOOLEAN  Locked;

  // Stage 1: Glitchless move to sec_mux = 2 (acpu_aux_clk = 300 MHz), pri_mux = 0
  // before touching HFPLL (never reprogram an HFPLL while it is the active source).
  KraitMuxSetSel (Cpmr, 2, 2, MirrorLpl);
  KraitMuxSetSel (Cpmr, 0, 0, MirrorLpl);

  if (TargetL == 0) {
    return FALSE;
  }

  // Stage 2: Disable HFPLL, program integer mode parameters & VCO band
  MmioWrite32 (Base + HFPLL_MODE, 0);
  ArmDataSynchronizationBarrier ();
  MicroSecondDelay (5);

  MmioWrite32 (Base + HFPLL_CONFIG_VAL, TargetCfg);
  MmioWrite32 (Base + HFPLL_M_VAL, 0);
  MmioWrite32 (Base + HFPLL_N_VAL, 1);
  MmioWrite32 (Base + HFPLL_L_VAL, TargetL);
  UserVal = HFPLL_USER_BASE | ((TargetL > HFPLL_LOW_VCO_MAX_L) ? HFPLL_USER_VCO_HIGH : 0U);
  MmioWrite32 (Base + HFPLL_USER_VAL, UserVal);
  ArmDataSynchronizationBarrier ();

  // Stage 3: Enable sequence from clock-krait.c::hfpll_clk_enable (0x2 -> 10us -> 0x6 -> lock -> 0x7)
  MmioWrite32 (Base + HFPLL_MODE, 0x2);
  ArmDataSynchronizationBarrier ();
  MicroSecondDelay (10);

  MmioWrite32 (Base + HFPLL_MODE, 0x6);
  ArmDataSynchronizationBarrier ();

  Locked = FALSE;
  for (Us = 0; Us < 5000; Us += 10) {
    if ((MmioRead32 (Base + HFPLL_STATUS) & HFPLL_LOCK_BIT) != 0) {
      Locked = TRUE;
      break;
    }

    MicroSecondDelay (10);
  }

  if (!Locked) {
    MmioWrite32 (Base + HFPLL_MODE, 0);
    ArmDataSynchronizationBarrier ();
    return FALSE;
  }

  MmioWrite32 (Base + HFPLL_MODE, 0x7);
  ArmDataSynchronizationBarrier ();
  MicroSecondDelay (5);

  // Stage 4: Switch pri_mux = 1 (hfpll_clk), then clear sec_mux = 0 so L2CPMR[3:0] == 0x1
  // (required by Windows QCpep8974.sys HAL_clk_KraitDetectMuxConfig: rejects bits[3:0] > 8!)
  KraitMuxSetSel (Cpmr, 0, 1, MirrorLpl);
  KraitMuxSetSel (Cpmr, 2, 0, MirrorLpl);
  return TRUE;
}

EFI_STATUS
EFIAPI
MpParkDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINTN       CodeSize;
  UINTN       Cpu;
  UINT32      Flags;
  UINT32      KpssVersion;
  INT32       TzRet;
  EFI_STATUS  Status;
  UINTN       Alive;
  UINT32      BspFreq;

  CodeSize = (UINTN)ParkEnd - (UINTN)ParkStart;
  BspFreq  = ReadCntFrq ();
  DEBUG ((DEBUG_INIT, "MpPark: park code %u bytes, mask 0x%x, BSP CNTFRQ %u\n", CodeSize, MPPARK_CORE_MASK, BspFreq));

  if ((CodeSize == 0) || (CodeSize > PARK_CODE_MAX)) {
    DEBUG ((DEBUG_ERROR, "MpPark: bad park code size %u, abort\n", CodeSize));
    return EFI_LOAD_ERROR;
  }

  //
  // 1+2. Park code and mailboxes. The window is mapped uncached in the
  //      UEFI memory map (DeviceMemoryMap.h "MPPark Code"), so plain stores
  //      reach DRAM; cache maintenance below is belt and braces.
  //
  SetMem ((VOID *)PARK_CODE_BASE, PARK_CODE_MAX + PARK_NUM_CPUS * SIZE_4KB, 0);
  CopyMem ((VOID *)PARK_CODE_BASE, ParkStart, CodeSize);
  for (Cpu = 0; Cpu < PARK_NUM_CPUS; Cpu++) {
    MmioWrite32 (PARK_MBOX (Cpu) + MBOX_PROCESSOR_ID, 0xFFFFFFFF);
  }

  WriteBackInvalidateDataCacheRange ((VOID *)PARK_CODE_BASE, PARK_CODE_MAX + PARK_NUM_CPUS * SIZE_4KB);
  InvalidateInstructionCacheRange ((VOID *)PARK_CODE_BASE, PARK_CODE_MAX);
  ArmDataSynchronizationBarrier ();

  //
  // 3. Tell TZ where CPU1..3 cold-boot.
  //
  Flags = 0;
  for (Cpu = 1; Cpu < PARK_NUM_CPUS; Cpu++) {
    if ((MPPARK_CORE_MASK & (1U << Cpu)) != 0) {
      Flags |= mColdBootFlag[Cpu];
    }
  }

  TzRet  = 0;
  Status = ScmSetBootAddr ((UINT32)PARK_CODE_BASE, Flags, &TzRet);
  DEBUG ((DEBUG_INIT, "MpPark: SCM SET_BOOT_ADDR(0x%x, flags 0x%x) -> TZ %d\n", (UINT32)PARK_CODE_BASE, Flags, TzRet));
  if (EFI_ERROR (Status)) {
    // Without a valid cold-boot address the APs would jump to garbage. Stay single core.
    DEBUG ((DEBUG_ERROR, "MpPark: TZ refused boot address, NOT starting APs\n"));
    return EFI_SUCCESS;
  }

  //
  // 4. Power the APs up (kernel early-boot path).
  //
  KpssVersion = MmioRead32 (KPSS_VERSION_REG);
  DEBUG ((DEBUG_INIT, "MpPark: KPSS version 0x%08x\n", KpssVersion));

  // the_gang == NULL in the kernel at this point -> enable max L2 phases once
  MmioWrite32 (L2_SAW_BASE + L2_SAW_VCTL_PHASES, 0x10003);
  ArmDataSynchronizationBarrier ();
  MicroSecondDelay (50);

  // Ensure GPLL0 (600 MHz -> acpu_aux_clk 300 MHz) is voted ON, safely raise VDD_APC
  // to 1.000 V via L2_SAW2 (if confirmed by hardware SAW2_PMIC_STS, boost L2 to 1036.8 MHz
  // and all 4 Krait cores to 1574.4 MHz; otherwise fail-safe clone CPU0's existing HFPLL0).
  {
    UINT32   Hfpll0Mode;
    UINT32   Hfpll0Stat;
    UINT32   Hfpll0L;
    UINT32   Hfpll0Cfg;
    UINT32   L2Cfg;
    UINT32   TargetL;
    UINT32   TargetCfg;
    BOOLEAN  VddRaised;
    UINTN    Us;

    MmioOr32 (GCC_GPLL0_ENA_VOTE, BIT0);
    for (Us = 0; Us < 1000; Us++) {
      if ((MmioRead32 (GCC_GPLL0_STATUS) & BIT17) != 0) {
        break;
      }

      MicroSecondDelay (10);
    }

    Hfpll0Mode = MmioRead32 (HFPLL_CPU_BASE (0) + HFPLL_MODE);
    Hfpll0Stat = MmioRead32 (HFPLL_CPU_BASE (0) + HFPLL_STATUS);
    Hfpll0L    = MmioRead32 (HFPLL_CPU_BASE (0) + HFPLL_L_VAL) & 0xFFU;
    Hfpll0Cfg  = MmioRead32 (HFPLL_CPU_BASE (0) + HFPLL_CONFIG_VAL);
    L2Cfg      = MmioRead32 (HFPLL_L2_BASE + HFPLL_CONFIG_VAL);
    TargetCfg  = (Hfpll0Cfg != 0) ? Hfpll0Cfg : HFPLL_CFG_DEFAULT;

    VddRaised = Saw2RaiseVddApc (VDD_APC_1000MV_SETPT);
    if (VddRaised) {
      // Boost L2 cache BEFORE releasing secondary cores (only CPU0 active on L2!)
      ReprogramKraitHfpll (HFPLL_L2_BASE, KRAIT_CPMR_L2, FALSE, TURBO_L2_L, (L2Cfg != 0) ? L2Cfg : HFPLL_CFG_DEFAULT);
      // Boost CPU0 itself to 1574.4 MHz via aux 300 MHz staging
      if (ReprogramKraitHfpll (HFPLL_CPU_BASE (0), KRAIT_CPMR_CPU (0), TRUE, TURBO_CPU_L, TargetCfg)) {
        TargetL = TURBO_CPU_L;
      } else {
        TargetL = 0;
      }
    } else if (((Hfpll0Mode & 0x7U) == 0x7U) &&
               ((Hfpll0Stat & HFPLL_LOCK_BIT) != 0) &&
               (Hfpll0L >= HFPLL_MIN_SAFE_L) &&
               (Hfpll0L <= 150U))
    {
      TargetL = (Hfpll0L > HFPLL_CAP_SAFE_L) ? HFPLL_CAP_SAFE_L : Hfpll0L;
    } else {
      TargetL = 0; // Stay safely on 300 MHz acpu_aux_clk
    }

    Alive = 0;
    for (Cpu = 1; Cpu < PARK_NUM_CPUS; Cpu++) {
      if ((MPPARK_CORE_MASK & (1U << Cpu)) == 0) {
        continue;
      }

      SecondaryCpuHsInit (Cpu, KpssVersion);
      ReleaseSecondary (Cpu);

      //
      // 5. Report and boost secondary core clock off 19.2 MHz QSB.
      //
      if (WaitAlive (Cpu)) {
        BOOLEAN  Boosted;

        Alive++;
        Boosted = ReprogramKraitHfpll (HFPLL_CPU_BASE (Cpu), KRAIT_CPMR_CPU (Cpu), TRUE, TargetL, TargetCfg);
        DEBUG ((
          DEBUG_INIT,
          "MpPark: CPU%u alive, MPIDR 0x%08x, CNTFRQ %u, HFPLL L=%u (%a)%a\n",
          Cpu,
          MmioRead32 (PARK_MBOX (Cpu) + MBOX_FW_MPIDR),
          MmioRead32 (PARK_MBOX (Cpu) + MBOX_FW_CNTFRQ),
          Boosted ? TargetL : 0,
          Boosted ? "LOCKED" : "AUX300",
          (MmioRead32 (PARK_MBOX (Cpu) + MBOX_FW_CNTFRQ) == 0) ? "  <-- CNTFRQ=0, DO NOT enable 4-CPU MADT" : ""
          ));
      } else {
        DEBUG ((DEBUG_ERROR, "MpPark: CPU%u did NOT come up (marker 0x%08x)\n", Cpu, MmioRead32 (PARK_MBOX (Cpu) + MBOX_FW_ALIVE)));
      }
    }
  }

  DEBUG ((DEBUG_INIT, "MpPark: %u AP(s) parked at 0x%x\n", Alive, (UINT32)PARK_MBOX_BASE));

  // Keep the result on the framebuffer log long enough to photograph it.
  MicroSecondDelay (MPPARK_HOLD_US);
  return EFI_SUCCESS;
}
