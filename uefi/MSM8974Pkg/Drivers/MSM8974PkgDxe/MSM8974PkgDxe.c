/** @file
*
*  Copyright (c) 2018, Linaro Ltd. All rights reserved.
*
*  This program and the accompanying materials
*  are licensed and made available under the terms and conditions of the BSD License
*  which accompanies this distribution.  The full text of the license may be found at
*  http://opensource.org/licenses/bsd-license.php
*
*  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
*  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.
*
**/

#include <Guid/EventGroup.h>
#include <Guid/GlobalVariable.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiLib.h>

#include <Protocol/Cpu.h>
#include <Protocol/DevicePathFromText.h>
#include <Protocol/EmbeddedGpio.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/PlatformBootManager.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/PartitionInfo.h>
#include <Library/LKEnvLib.h>
#include <Protocol/QcomPm8x41.h>

#include "MSM8974PkgDxe.h"
#include "SbcpFlightPolicy.h"
#include "UefiDb.h"

STATIC EFI_GUID mMsSbcpGuid = {
  0x77FA9ABD, 0x0359, 0x4D32, { 0xBD, 0x60, 0x28, 0xF4, 0xE7, 0x8F, 0x78, 0x4B }
};
STATIC EFI_GUID mEfiImgSecDbGuid = {
  0xD719B2CB, 0x3D3A, 0x4596, { 0xA3, 0xBC, 0xDA, 0xD0, 0x0E, 0x67, 0x65, 0x6F }
};
STATIC UINT32   mSbcpSetSt = 0xEEEEEEEE;
STATIC UINT32   mSbcpGetSz = 0x00000000;
STATIC UINT32   mSbSetSt   = 0xEEEEEEEE;
STATIC UINT32   mSmSetSt   = 0xEEEEEEEE;
STATIC UINT32   mDbSetSt   = 0xEEEEEEEE;

EFI_CPU_ARCH_PROTOCOL     *gCpu;
STATIC UINT32             mGpuDiag[12];
STATIC UINT32             mWcnDiag[8];
STATIC UINT32             mRpmDiag[5];
STATIC UINT32             mWinSnap[23];
STATIC UINT32             mUefiDisp[18];
STATIC QCOM_PM8X41_PROTOCOL *mPm8x41 = NULL;

/* ===== Phase C2: Minimal RPM-SMD client for MSM8974 (PM8841 S4 VDD_GFX + gfx3d_clk_src) ===== */
#define SMEM_BASE        0x0FA00000u
#define SMEM_TOC         (SMEM_BASE + 0xD0u)
#define SMEM_TOC_MAGIC   (SMEM_BASE + 0x200000u - 0x1000u)
#define APCS_IPC_RPM     0xF9011008u
#define SMD_SS_CLOSED    0u
#define SMD_SS_OPENING   1u
#define SMD_SS_OPENED    2u
#define SMD_SS_CLOSING   4u
#define HC_STATE         0x00
#define HC_FDSR          0x04
#define HC_FCTS          0x08
#define HC_FCD           0x0C
#define HC_FHEAD         0x14
#define HC_FTAIL         0x18
#define HC_FSTATE        0x1C
#define HC_FBLK          0x20
#define HC_TAIL          0x24
#define HC_HEAD          0x28
#define HC_SIZE          0x2C

typedef struct {
  UINT32 Tx, Rx, TxFifo, RxFifo, Mask;
} RPM_SMD_CH;

STATIC UINT32 mRpmMsgId = 1;

STATIC UINT32
SmemGetItem (
  UINT32  Id,
  UINT32  *Size
  )
{
  UINT32 E = SMEM_TOC + Id * 16;
  UINT32 Base;
  if (MmioRead32 (E) == 0) return 0;
  *Size = MmioRead32 (E + 8);
  Base  = MmioRead32 (E + 12) & 0xFFFFFFFCu;
  return (Base ? Base : SMEM_BASE) + MmioRead32 (E + 4);
}

STATIC VOID
SmdNotify (
  VOID
  )
{
  MemoryFence ();
  MmioWrite32 (APCS_IPC_RPM, 0x1);
}

STATIC VOID
SmdSetState (
  RPM_SMD_CH  *Ch,
  UINT32      S
  )
{
  UINT32 F = (S == SMD_SS_OPENED) ? 1 : 0;
  MmioWrite32 (Ch->Tx + HC_FDSR, F);
  MmioWrite32 (Ch->Tx + HC_FCTS, F);
  MmioWrite32 (Ch->Tx + HC_FCD,  F);
  MmioWrite32 (Ch->Tx + HC_STATE, S);
  MmioWrite32 (Ch->Tx + HC_FSTATE, 1);
  SmdNotify ();
}

STATIC BOOLEAN
SmdWaitRx (
  RPM_SMD_CH  *Ch,
  UINT32      A,
  UINT32      B,
  UINT32      Us
  )
{
  for (; Us; Us -= 10) {
    UINT32 S = MmioRead32 (Ch->Rx + HC_STATE);
    if (S == A || S == B) return TRUE;
    MicroSecondDelay (10);
  }
  return FALSE;
}

STATIC EFI_STATUS
RpmSmdOpen (
  RPM_SMD_CH  *Ch
  )
{
  STATIC CONST UINT32 Ids[2][3] = { { 13, 14, 338 }, { 266, 138, 202 } };
  STATIC CONST CHAR8  Name[] = "rpm_requests";
  UINT32 T, I, J, Tbl, Sz, Ctl, Fifo, FSz, Cid, S;

  for (T = 0; T < 2; T++) {
    if ((Tbl = SmemGetItem (Ids[T][0], &Sz)) == 0) continue;
    for (I = 0; I < Sz / 32; I++) {
      UINT32 E = Tbl + I * 32;
      for (J = 0; J < sizeof (Name); J++) {
        if (MmioRead8 (E + J) != (UINT8)Name[J]) break;
      }
      if (J != sizeof (Name) || (MmioRead32 (E + 24) & 0xFF) != 15) continue;
      Cid  = MmioRead32 (E + 20);
      Ctl  = SmemGetItem (Ids[T][1] + Cid, &Sz);
      Fifo = SmemGetItem (Ids[T][2] + Cid, &FSz);
      if (!Ctl || !Fifo || !FSz || (FSz & (FSz - 1))) return EFI_DEVICE_ERROR;
      Ch->Tx = Ctl;
      Ch->Rx = Ctl + HC_SIZE;
      Ch->TxFifo = Fifo;
      Ch->RxFifo = Fifo + FSz / 2;
      Ch->Mask = FSz / 2 - 1;
      goto Found;
    }
  }
  return EFI_NOT_FOUND;

Found:
  if (MmioRead32 (Ch->Tx + HC_STATE) == SMD_SS_OPENED &&
      MmioRead32 (Ch->Rx + HC_STATE) == SMD_SS_OPENED) {
    return EFI_SUCCESS;
  }
  S = MmioRead32 (Ch->Tx + HC_STATE);
  if (S == SMD_SS_CLOSED || S == SMD_SS_CLOSING) {
    MmioWrite32 (Ch->Rx + HC_TAIL, 0);
    MmioWrite32 (Ch->Tx + HC_HEAD, 0);
    MmioWrite32 (Ch->Tx + HC_FBLK, 0);
  }
  SmdSetState (Ch, SMD_SS_OPENING);
  if (!SmdWaitRx (Ch, SMD_SS_OPENED, SMD_SS_OPENED, 1000000)) return EFI_TIMEOUT;
  SmdSetState (Ch, SMD_SS_OPENED);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
SmdWrite (
  RPM_SMD_CH    *Ch,
  CONST UINT32  *W,
  UINT32        N
  )
{
  UINT32 Head = MmioRead32 (Ch->Tx + HC_HEAD);
  UINT32 Tail = MmioRead32 (Ch->Tx + HC_TAIL);
  UINT32 Avail = Ch->Mask - ((Head - Tail) & Ch->Mask) + 1;
  UINT32 I;
  Avail = (Avail < 4) ? 0 : Avail - 4;
  if ((Head & 3) || Avail < N * 4) return EFI_OUT_OF_RESOURCES;
  for (I = 0; I < N; I++) {
    MmioWrite32 (Ch->TxFifo + Head, W[I]);
    Head = (Head + 4) & Ch->Mask;
  }
  MemoryFence ();
  MmioWrite32 (Ch->Tx + HC_HEAD, Head);
  MemoryFence ();
  MmioWrite32 (Ch->Tx + HC_FHEAD, 1);
  SmdNotify ();
  return EFI_SUCCESS;
}

STATIC UINT32
SmdRxAvail (
  RPM_SMD_CH  *Ch
  )
{
  return (MmioRead32 (Ch->Rx + HC_HEAD) - MmioRead32 (Ch->Rx + HC_TAIL)) & Ch->Mask;
}

STATIC EFI_STATUS
RpmSend (
  RPM_SMD_CH  *Ch,
  UINT32      Set,
  UINT32      Type,
  UINT32      Id,
  UINT32      K0,
  UINT32      V0,
  UINT32      K1,
  UINT32      V1,
  UINT32      Nkvp
  )
{
  UINT32 P[19], Ack[32];
  UINT32 DataLen = Nkvp * 12, N = 0, Tail, Len, I, Try, Us;
  UINT32 MsgId = ++mRpmMsgId;
  EFI_STATUS St;

  P[N++] = 8 + 20 + DataLen; P[N++] = 0; P[N++] = 0; P[N++] = 0; P[N++] = 0;
  P[N++] = 0x00716572;       P[N++] = 20 + DataLen;
  P[N++] = MsgId;            P[N++] = Set;
  P[N++] = Type;             P[N++] = Id;
  P[N++] = DataLen;
  P[N++] = K0;               P[N++] = 4; P[N++] = V0;
  if (Nkvp > 1) {
    P[N++] = K1;             P[N++] = 4; P[N++] = V1;
  }
  St = SmdWrite (Ch, P, N);
  if (EFI_ERROR (St)) return St;

  for (Try = 0; Try < 4; Try++) {
    for (Us = 0; SmdRxAvail (Ch) < 20; Us += 10) {
      if (Us >= 1000000) return EFI_TIMEOUT;
      MicroSecondDelay (10);
    }
    Tail = MmioRead32 (Ch->Rx + HC_TAIL);
    Len  = MmioRead32 (Ch->RxFifo + Tail);
    if ((Tail & 3) || (Len & 3) || Len > sizeof (Ack)) return EFI_PROTOCOL_ERROR;
    for (Us = 0; SmdRxAvail (Ch) < 20 + Len; Us += 10) {
      if (Us >= 100000) return EFI_TIMEOUT;
      MicroSecondDelay (10);
    }
    Tail = (Tail + 20) & Ch->Mask;
    for (I = 0; I < Len / 4; I++) {
      Ack[I] = MmioRead32 (Ch->RxFifo + Tail);
      Tail = (Tail + 4) & Ch->Mask;
    }
    MemoryFence ();
    MmioWrite32 (Ch->Rx + HC_TAIL, Tail);
    MemoryFence ();
    MmioWrite32 (Ch->Tx + HC_FTAIL, 1);
    SmdNotify ();
    if (Len < 20 || Ack[4] != MsgId) continue;
    if (Ack[1] == 12) return EFI_SUCCESS;
    return EFI_DEVICE_ERROR;
  }
  return EFI_NOT_FOUND;
}

STATIC VOID
RpmSmdClose (
  RPM_SMD_CH  *Ch
  )
{
  SmdSetState (Ch, SMD_SS_CLOSING);
  SmdWaitRx (Ch, SMD_SS_CLOSING, SMD_SS_CLOSED, 200000);
  SmdSetState (Ch, SMD_SS_CLOSED);
  SmdWaitRx (Ch, SMD_SS_CLOSED, SMD_SS_CLOSED, 200000);
  MmioWrite32 (Ch->Tx + HC_HEAD, 0);
  MmioWrite32 (Ch->Rx + HC_TAIL, 0);
  MmioWrite32 (Ch->Tx + HC_FBLK, 0);
  MemoryFence ();
}

#ifdef S1_SPK
/* S1 loudspeaker: NXP TFA9890 on BLSP1 QUP6 pins (SCL TLMM30, SDA TLMM29), addr 0x36, reset TLMM77 (active high),
 * audio from SEC_MI2S (TLMM79 SCK, 80 WS, 81 DATA0, 82 DATA1). I2C is bit-banged: no QUP clock or driver needed.
 * The chip's DSP needs vendor firmware + a running bit clock, so it is bypassed (same registers as Linux tfa989x.c)
 * with the boost converter in follower mode, i.e. output is limited by the battery voltage. */
STATIC UINT32 mS1Diag = 0x51FF0000;
#define S1_CFG(p)  (0xFD511000 + (p) * 0x10)
#define S1_IO(p)   (0xFD511004 + (p) * 0x10)
#define S1_SCL     30
#define S1_SDA     29

STATIC VOID S1Hi (UINT32 Pin) { MmioWrite32 (S1_CFG (Pin), 3); MicroSecondDelay (3); }
STATIC VOID S1Lo (UINT32 Pin) { MmioWrite32 (S1_IO (Pin), 0); MmioWrite32 (S1_CFG (Pin), BIT9 | 3); MicroSecondDelay (3); }

STATIC VOID S1ClkHi (VOID)
{
  UINTN i;
  S1Hi (S1_SCL);
  for (i = 0; i < 1000 && (MmioRead32 (S1_IO (S1_SCL)) & BIT0) == 0; i++) MicroSecondDelay (1);
}
STATIC VOID S1Start (VOID) { S1Hi (S1_SDA); S1ClkHi (); S1Lo (S1_SDA); S1Lo (S1_SCL); }
STATIC VOID S1Stop  (VOID) { S1Lo (S1_SDA); S1ClkHi (); S1Hi (S1_SDA); }

STATIC UINT32 S1Send (UINT32 Byte)
{
  INTN   i;
  UINT32 Nak;
  for (i = 7; i >= 0; i--) {
    if ((Byte >> i) & 1) S1Hi (S1_SDA); else S1Lo (S1_SDA);
    S1ClkHi ();
    S1Lo (S1_SCL);
  }
  S1Hi (S1_SDA);
  S1ClkHi ();
  Nak = MmioRead32 (S1_IO (S1_SDA)) & BIT0;
  S1Lo (S1_SCL);
  return Nak;
}
STATIC UINT32 S1Recv (BOOLEAN Ack)
{
  UINT32 v = 0;
  UINTN  i;
  S1Hi (S1_SDA);
  for (i = 0; i < 8; i++) {
    S1ClkHi ();
    v = (v << 1) | (MmioRead32 (S1_IO (S1_SDA)) & BIT0);
    S1Lo (S1_SCL);
  }
  if (Ack) S1Lo (S1_SDA); else S1Hi (S1_SDA);
  S1ClkHi ();
  S1Lo (S1_SCL);
  S1Hi (S1_SDA);
  return v;
}
STATIC UINT32 S1Rd (UINT32 Reg, UINT32 *Val)
{
  UINT32 Nak;
  S1Start (); Nak = S1Send (0x6C); Nak |= S1Send (Reg);
  S1Start (); Nak |= S1Send (0x6D);
  *Val = S1Recv (TRUE) << 8; *Val |= S1Recv (FALSE);
  S1Stop ();
  return Nak;
}
STATIC UINT32 S1Wr (UINT32 Reg, UINT32 Val)
{
  UINT32 Nak;
  S1Start (); Nak = S1Send (0x6C); Nak |= S1Send (Reg); Nak |= S1Send (Val >> 8 & 0xFF); Nak |= S1Send (Val & 0xFF);
  S1Stop ();
  return Nak;
}
STATIC UINT32 S1Upd (UINT32 Reg, UINT32 Mask, UINT32 Val)
{
  UINT32 Old = 0;
  if (S1Rd (Reg, &Old) != 0) return 1;
  return S1Wr (Reg, (Old & ~Mask) | Val);
}

/* Result: 51 ee rr ss: ee = 00 OK / FF no answer / EE wrong chip / 0E write error; rr = REV; ss = SYS_CTRL[7:0] */
STATIC VOID S1SpeakerInit (VOID)
{
  UINT32 Rev = 0, Sys = 0, Err, i;

  for (i = 79; i <= 82; i++) MmioWrite32 (S1_CFG (i), (3 << 6) | (1 << 2));   /* FUNC_1, 8mA, no pull */
  MmioWrite32 (S1_IO (77), BIT1);
  MmioWrite32 (S1_CFG (77), BIT9);
  MicroSecondDelay (1000);
  MmioWrite32 (S1_IO (77), 0);
  MicroSecondDelay (5000);

  S1Rd (0x03, &Rev);                                   /* dummy read, as Linux does */
  if (S1Rd (0x03, &Rev) != 0) { mS1Diag = 0x51FF0000; goto Done; }
  if ((Rev & 0xFF) != 0x80)   { mS1Diag = 0x51EE0000 | ((Rev & 0xFF) << 8); goto Done; }

  Err  = S1Wr (0x09, BIT1);                            /* I2CR: registers to default */
  MicroSecondDelay (2000);
  Err |= S1Wr (0x40, 0x5A6B);
  Err |= S1Upd (0x59, 0, 0x3);
  Err |= S1Wr (0x40, 0x0000);
  Err |= S1Wr (0x47, 0x7BE1);
  Err |= S1Upd (0x04, 0xF0C0, 0x8000);                 /* 48kHz, CHSA = I2S left: DSP bypassed */
  Err |= S1Upd (0x0A, 0x7E00, 0x0600);                 /* DCDC compensation off, 8 ohm */
  Err |= S1Upd (0x09, BIT4 | BIT2 | BIT6, 0);          /* DCA=0 follower, CFE=0, AMPC=0 */
  Err |= S1Upd (0x09, BIT0, BIT3);                     /* AMPE=1, PWDN=0: starts by itself once the bit clock runs */
  Err |= S1Rd (0x09, &Sys);
  mS1Diag = 0x51000000 | ((Err != 0) ? 0x000E0000 : 0) | ((Rev & 0xFF) << 8) | (Sys & 0xFF);
Done:
  MmioWrite32 (S1_CFG (S1_SCL), (3 << 2) | 3);          /* give the pins back to QUP6: FUNC_3, 2mA, pull-up */
  MmioWrite32 (S1_CFG (S1_SDA), (3 << 2) | 3);
}
#endif

#ifdef A1_AUDIO
STATIC UINT32 mA1Cx = 0xEEEEEEEE;
#ifdef A4_CODEC
STATIC UINT32 mA4Fail  = 0xF;
STATIC UINT32 mA4Tlmm7x = 0;
#endif
#ifdef CAM1_REAR
STATIC UINT32 mCamRpmFail = 0;
STATIC CHAR8  mCamDiagStr[1536];
STATIC UINTN  mCamDiagLen = 0;

STATIC VOID CamBbRelease (UINT32 Pin) { MmioWrite32 (0xFD511000UL + Pin * 0x10UL, 0U); MemoryFence (); }
STATIC VOID CamBbLow     (UINT32 Pin) { MmioWrite32 (0xFD511004UL + Pin * 0x10UL, 0U); MmioWrite32 (0xFD511000UL + Pin * 0x10UL, BIT9); MemoryFence (); }
STATIC UINT32 CamBbIn    (UINT32 Pin) { return MmioRead32 (0xFD511004UL + Pin * 0x10UL) & 1U; }
STATIC VOID CamBbStart (VOID) { CamBbRelease (19); CamBbRelease (20); MicroSecondDelay (6); CamBbLow (19); MicroSecondDelay (6); CamBbLow (20); MicroSecondDelay (6); }
STATIC VOID CamBbStop  (VOID) { CamBbLow (19); MicroSecondDelay (6); CamBbRelease (20); MicroSecondDelay (6); CamBbRelease (19); MicroSecondDelay (6); }
STATIC UINT32 CamBbWrByte (UINT8 B) {
  UINT32 i, Ack;
  for (i = 0; i < 8; i++) {
    if (B & 0x80U) CamBbRelease (19); else CamBbLow (19);
    MicroSecondDelay (4);
    CamBbRelease (20);
    MicroSecondDelay (6);
    CamBbLow (20);
    MicroSecondDelay (4);
    B <<= 1;
  }
  CamBbRelease (19);
  MicroSecondDelay (4);
  CamBbRelease (20);
  MicroSecondDelay (6);
  Ack = (CamBbIn (19) == 0) ? 1U : 0U;
  CamBbLow (20);
  MicroSecondDelay (4);
  return Ack;
}
STATIC UINT8 CamBbRdByte (UINT32 SendAck) {
  UINT32 i;
  UINT8 V = 0;
  CamBbRelease (19);
  for (i = 0; i < 8; i++) {
    MicroSecondDelay (4);
    CamBbRelease (20);
    MicroSecondDelay (6);
    V = (UINT8)((V << 1) | CamBbIn (19));
    CamBbLow (20);
    MicroSecondDelay (4);
  }
  if (SendAck) CamBbLow (19); else CamBbRelease (19);
  MicroSecondDelay (4);
  CamBbRelease (20);
  MicroSecondDelay (6);
  CamBbLow (20);
  CamBbRelease (19);
  MicroSecondDelay (4);
  return V;
}
STATIC UINT32 CamBbRead16 (UINT8 Sid7, UINT16 Reg, UINT16 *OutVal) {
  UINT32 A0, A1, A2, A3;
  UINT8 Hi, Lo;
  CamBbStart ();
  A0 = CamBbWrByte ((UINT8)(Sid7 << 1));
  A1 = A0 ? CamBbWrByte ((UINT8)(Reg >> 8)) : 0;
  A2 = A1 ? CamBbWrByte ((UINT8)(Reg & 0xFFU)) : 0;
  CamBbStart ();
  A3 = A2 ? CamBbWrByte ((UINT8)((Sid7 << 1) | 1U)) : 0;
  if (A3) {
    Hi = CamBbRdByte (1);
    Lo = CamBbRdByte (0);
    *OutVal = (UINT16)(((UINT16)Hi << 8) | Lo);
  } else {
    *OutVal = 0xFFFFU;
  }
  CamBbStop ();
  return (A0 | (A1 << 1) | (A2 << 2) | (A3 << 3));
}
#endif
#ifdef M1_SDCARD
STATIC UINT32 mM1Fail  = 0x3;
#endif

#endif
STATIC EFI_STATUS
RpmEnableGfxRails (
  OUT UINT32  *OutOpenSt,
  OUT UINT32  *OutSmpb4St,
  OUT UINT32  *OutClkSt,
  OUT UINT32  *OutOcmpSt
  )
{
  RPM_SMD_CH Ch;
  EFI_STATUS St;
  UINT32     RegId, Key;
  *OutOpenSt  = 0xEEEEEEEE;
  *OutSmpb4St = 0xEEEEEEEE;
  *OutClkSt   = 0xEEEEEEEE;
  *OutOcmpSt  = 0xEEEEEEEE;

  St = RpmSmdOpen (&Ch);
  *OutOpenSt = (UINT32)St;
  if (EFI_ERROR (St)) return St;

  /* PM8841 S2 (VDD_CX / vdd_dig): swen=1, corn=4 (NORMAL) to guarantee L2 @ 1036.8 MHz & BIMC @ 533 MHz */
  mRpmDiag[4] = (UINT32)RpmSend (&Ch, 0, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 4, 2);
  RpmSend (&Ch, 1, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 4, 2);
#ifdef A1_AUDIO
  /* A1 audio: ADSP boot needs VDD_CX = SUPER_TURBO (corn=6), same proxy vote as onyx pil-q6v5.c */
  mA1Cx = (UINT32)RpmSend (&Ch, 0, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 6, 2);
  RpmSend (&Ch, 1, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 6, 2);
#ifdef A4_CODEC
  /* WCD9320 rails (onyx dtb taiko_codec): S2 2.15V, S3 1.8V, L1 1.225V (LPM limit 10mA -> HPM, 100mA) + div_clk1
   * (MCLK 9.6MHz). Mi 4 does the same through PEP (S2/S3/DIV_CLK_1), there is no PEP here so keep them on.
   * smpa=0x61706D73, ldoa=0x616F646C, clka=0x616B6C63 (div_clk1 id=11, key swen) */
  mA4Fail = 0;
  if (RpmSend (&Ch, 0, 0x61706D73, 2, 0x6E657773, 1, 0x00007675, 2150000, 2) != EFI_SUCCESS) mA4Fail |= BIT0;
  RpmSend (&Ch, 1, 0x61706D73, 2, 0x6E657773, 1, 0x00007675, 2150000, 2);
  if (RpmSend (&Ch, 0, 0x61706D73, 3, 0x6E657773, 1, 0x00007675, 1800000, 2) != EFI_SUCCESS) mA4Fail |= BIT1;
  RpmSend (&Ch, 1, 0x61706D73, 3, 0x6E657773, 1, 0x00007675, 1800000, 2);
  if (RpmSend (&Ch, 0, 0x616F646C, 1, 0x6E657773, 1, 0x00007675, 1225000, 2) != EFI_SUCCESS) mA4Fail |= BIT2;
  RpmSend (&Ch, 0, 0x616F646C, 1, 0x646D736C, 1, 0x0000616D, 100, 2);
  RpmSend (&Ch, 1, 0x616F646C, 1, 0x6E657773, 1, 0x00007675, 1225000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 1, 0x646D736C, 1, 0x0000616D, 100, 2);
  if (RpmSend (&Ch, 0, 0x616B6C63, 11, 0x6E657773, 1, 0, 0, 1) != EFI_SUCCESS) mA4Fail |= BIT3;
  RpmSend (&Ch, 1, 0x616B6C63, 11, 0x6E657773, 1, 0, 0, 1);
#endif
#endif
#ifdef L1_ALS
  /* APDS-9921 light sensor (onyx dtb): PM8941 LVS1 (vsa=0x00617376 id=1) + LDO18 (ldoa=0x616F646C id=18, 1.8V, HPM 20mA).
   * Both are RPM-managed (qcom,rpm-regulator-smd, set=3); direct SPMI writes are ignored/overridden by RPM. */
  {
    UINT32 StVsa, StL18, PinSt;
    StVsa = (UINT32)RpmSend (&Ch, 0, 0x00617376, 1, 0x6E657773, 1, 0, 0, 1);
    RpmSend (&Ch, 1, 0x00617376, 1, 0x6E657773, 1, 0, 0, 1);
    StL18 = (UINT32)RpmSend (&Ch, 0, 0x616F646C, 18, 0x6E657773, 1, 0x00007675, 1800000, 2);
    RpmSend (&Ch, 0, 0x616F646C, 18, 0x646D736C, 1, 0x0000616D, 20, 2);
    RpmSend (&Ch, 1, 0x616F646C, 18, 0x6E657773, 1, 0x00007675, 1800000, 2);
    RpmSend (&Ch, 1, 0x616F646C, 18, 0x646D736C, 1, 0x0000616D, 20, 2);
    MicroSecondDelay (5000);
    PinSt = ((MmioRead32 (0xFD511004UL + 10 * 0x10) & 1) << 4) |
            ((MmioRead32 (0xFD511004UL + 11 * 0x10) & 1) << 5) |
            ((MmioRead32 (0xFD511004UL + 74 * 0x10) & 1) << 6);
    MmioWrite32 (0xFE80563CUL, 0xA1580000UL | PinSt | ((StVsa != 0) ? 1UL : 0UL) | ((StL18 != 0) ? 2UL : 0UL));
    MemoryFence ();
  }
#endif
#ifdef M1_SDCARD
  /* MicroSD (SDC2, onyx dtb): PM8941 L21 (ldoa id=21, 2.95V, HPM 800mA) before L13 (ldoa id=13, 2.95V, HPM 50mA).
   * Both are RPM-managed (qcom,rpm-regulator-smd, set=3); vote Active (0) + Sleep (1) via RPM-SMD. */
  mM1Fail = 0;
  if (RpmSend (&Ch, 0, 0x616F646C, 21, 0x6E657773, 1, 0x00007675, 2950000, 2) != EFI_SUCCESS) mM1Fail |= BIT0;
  RpmSend (&Ch, 0, 0x616F646C, 21, 0x646D736C, 1, 0x0000616D, 800, 2);
  RpmSend (&Ch, 1, 0x616F646C, 21, 0x6E657773, 1, 0x00007675, 2950000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 21, 0x646D736C, 1, 0x0000616D, 800, 2);
  MicroSecondDelay (1000);
  if (RpmSend (&Ch, 0, 0x616F646C, 13, 0x6E657773, 1, 0x00007675, 2950000, 2) != EFI_SUCCESS) mM1Fail |= BIT1;
  RpmSend (&Ch, 0, 0x616F646C, 13, 0x646D736C, 1, 0x0000616D, 50, 2);
  RpmSend (&Ch, 1, 0x616F646C, 13, 0x6E657773, 1, 0x00007675, 2950000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 13, 0x646D736C, 1, 0x0000616D, 50, 2);
  MicroSecondDelay (5000);
#endif
#ifdef SIM1_MODEM
  /* Phase SIM1 (MPSS / Q6V5-MSS, onyx dtb): PM8841 S1 (vdd_mx 1.05V), S2 (vdd_cx corner=5), S3 (vdd_mss 1.05V).
   * PM8941 L12 (vdd_pll 1.8V) & CXO (clk0 id=0) are already voted ON below in the C1 block. */
  RpmSend (&Ch, 0, 0x62706D73, 1, 0x6E657773, 1, 0x00007675, 1050000, 2);
  RpmSend (&Ch, 1, 0x62706D73, 1, 0x6E657773, 1, 0x00007675, 1050000, 2);
  RpmSend (&Ch, 0, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 5, 2);
  RpmSend (&Ch, 1, 0x62706D73, 2, 0x6E657773, 1, 0x6E726F63, 5, 2);
  RpmSend (&Ch, 0, 0x62706D73, 3, 0x6E657773, 1, 0x00007675, 1050000, 2);
  RpmSend (&Ch, 1, 0x62706D73, 3, 0x6E657773, 1, 0x00007675, 1050000, 2);
  MicroSecondDelay (5000);
#endif
#ifdef CAM1_REAR
  /* Phase CAM1 (Rear 13MP Samsung S5K3M2 + DW9714 VCM, onyx dtb):
   * PM8941 L17 (2.8V cam_vana, 100mA HPM), LVS3 (1.8V cam_vio), L23 (2.8V cam_vaf, 60mA HPM).
   * L12 (1.8V mipi_csi_vdd) is voted ON in C1 block; cam_vdig (1.05V) is controlled via TLMM GPIO 57. */
  mCamRpmFail = 0;
  if (RpmSend (&Ch, 0, 0x616F646C, 17, 0x6E657773, 1, 0x00007675, 2800000, 2) != EFI_SUCCESS) mCamRpmFail |= BIT0;
  RpmSend (&Ch, 0, 0x616F646C, 17, 0x646D736C, 1, 0x0000616D, 100, 2);
  RpmSend (&Ch, 1, 0x616F646C, 17, 0x6E657773, 1, 0x00007675, 2800000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 17, 0x646D736C, 1, 0x0000616D, 100, 2);
  if (RpmSend (&Ch, 0, 0x00617376, 3,  0x6E657773, 1, 0, 0, 1) != EFI_SUCCESS) mCamRpmFail |= BIT1;
  RpmSend (&Ch, 1, 0x00617376, 3,  0x6E657773, 1, 0, 0, 1);
  if (RpmSend (&Ch, 0, 0x616F646C, 23, 0x6E657773, 1, 0x00007675, 2800000, 2) != EFI_SUCCESS) mCamRpmFail |= BIT2;
  RpmSend (&Ch, 0, 0x616F646C, 23, 0x646D736C, 1, 0x0000616D, 60, 2);
  RpmSend (&Ch, 1, 0x616F646C, 23, 0x6E657773, 1, 0x00007675, 2800000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 23, 0x646D736C, 1, 0x0000616D, 60, 2);
  MicroSecondDelay (5000);
#endif

  /* PM8841 S4 (VDD_GFX): swen=1, corn=5 (Turbo) for Active (0) and Sleep (1) sets */
  St = RpmSend (&Ch, 0, 0x62706D73, 4, 0x6E657773, 1, 0x6E726F63, 5, 2);
  *OutSmpb4St = (UINT32)St;
  RpmSend (&Ch, 1, 0x62706D73, 4, 0x6E657773, 1, 0x6E726F63, 5, 2);

  /* bimc_clk: RPM_MEM_CLK_TYPE (clk2), BIMC_ID=0, KHz=533000 (LPDDR3 safe speedup) */
  RpmSend (&Ch, 0, 0x326B6C63, 0, 0x007A484B, 533000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x326B6C63, 0, 0x007A484B, 533000, 0, 0, 1);

  /* gfx3d_clk_src: RPM_MEM_CLK_TYPE (clk2), OXILI_ID=1, KHz=389000 (8974PRO-AA pwrlevel@2, within corn=5 Turbo) */
  St = RpmSend (&Ch, 0, 0x326B6C63, 1, 0x007A484B, 389000, 0, 0, 1);
  *OutClkSt = (UINT32)St;
  RpmSend (&Ch, 1, 0x326B6C63, 1, 0x007A484B, 389000, 0, 0, 1);

  /* ocmemgx_clk: RPM_MEM_CLK_TYPE (clk2), OCMEM_ID=2, KHz=300000 (1 key, matches Linux clock-8974.c) */
  *OutOcmpSt = (UINT32)RpmSend (&Ch, 0, 0x326B6C63, 2, 0x007A484B, 300000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x326B6C63, 2, 0x007A484B, 300000, 0, 0, 1);
  /* mmssnoc_ahb_clk (clk1 id=3), snoc_clk (clk1 id=1), cnoc_clk (clk1 id=2) */
  RpmSend (&Ch, 0, 0x316B6C63, 3, 0x007A484B, 75000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x316B6C63, 3, 0x007A484B, 75000, 0, 0, 1);
  RpmSend (&Ch, 0, 0x316B6C63, 1, 0x007A484B, 150000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x316B6C63, 1, 0x007A484B, 150000, 0, 0, 1);
  RpmSend (&Ch, 0, 0x316B6C63, 2, 0x007A484B, 50000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x316B6C63, 2, 0x007A484B, 50000, 0, 0, 1);
#ifndef PHASE_C2_DAILY
  /* pnoc_clk (clk1 id=0) for eMMC / USB / BLSP / Crypto Engine bus bandwidth */
  RpmSend (&Ch, 0, 0x316B6C63, 0, 0x007A484B, 100000, 0, 0, 1);
  RpmSend (&Ch, 1, 0x316B6C63, 0, 0x007A484B, 100000, 0, 0, 1);
#endif

#ifndef PHASE_C2_DAILY
  /* Phase C1 (Wi-Fi WCN3680 / Pronto): Vote PM8941 L6 (1.8V iris_vddxo, 100mA HPM),
   * L11 (1.3V iris_vddrfa, 100mA HPM), L12 (1.8V vdd_pronto_pll, 10mA HPM),
   * L19 (3.0V iris_vddpa, 515mA HPM) + CXO (clk0 id=0) ON for Active & Sleep sets.
   * RPM keys from onyx rpm-regulator-smd.c: ldoa=0x616F646C, swen=0x6E657773, uv=0x00007675,
   * lsmd=0x646D736C (1=HPM), ma=0x0000616D (load mA), Enab=0x62616E45 */
  MmioWrite32 (0xFE805600UL, 0xC1000001UL); MemoryFence ();
  mWcnDiag[0] = (UINT32)RpmSend (&Ch, 0, 0x616F646C, 6,  0x6E657773, 1, 0x00007675, 1800000, 2);
  RpmSend (&Ch, 0, 0x616F646C, 6,  0x646D736C, 1, 0x0000616D, 100, 2);
  RpmSend (&Ch, 1, 0x616F646C, 6,  0x6E657773, 1, 0x00007675, 1800000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 6,  0x646D736C, 1, 0x0000616D, 100, 2);
  MmioWrite32 (0xFE805604UL, mWcnDiag[0]); MmioWrite32 (0xFE805600UL, 0xC1000002UL); MemoryFence ();
  mWcnDiag[1] = (UINT32)RpmSend (&Ch, 0, 0x616F646C, 11, 0x6E657773, 1, 0x00007675, 1300000, 2);
  RpmSend (&Ch, 0, 0x616F646C, 11, 0x646D736C, 1, 0x0000616D, 100, 2);
  RpmSend (&Ch, 1, 0x616F646C, 11, 0x6E657773, 1, 0x00007675, 1300000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 11, 0x646D736C, 1, 0x0000616D, 100, 2);
  MmioWrite32 (0xFE805608UL, mWcnDiag[1]); MmioWrite32 (0xFE805600UL, 0xC1000003UL); MemoryFence ();
  mWcnDiag[2] = (UINT32)RpmSend (&Ch, 0, 0x616F646C, 12, 0x6E657773, 1, 0x00007675, 1800000, 2);
  RpmSend (&Ch, 0, 0x616F646C, 12, 0x646D736C, 1, 0x0000616D, 150, 2);
  RpmSend (&Ch, 1, 0x616F646C, 12, 0x6E657773, 1, 0x00007675, 1800000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 12, 0x646D736C, 1, 0x0000616D, 150, 2);
  MmioWrite32 (0xFE80560CUL, mWcnDiag[2]); MmioWrite32 (0xFE805600UL, 0xC1000004UL); MemoryFence ();
  mWcnDiag[3] = (UINT32)RpmSend (&Ch, 0, 0x616F646C, 19, 0x6E657773, 1, 0x00007675, 3000000, 2);
  RpmSend (&Ch, 0, 0x616F646C, 19, 0x646D736C, 1, 0x0000616D, 515, 2);
  RpmSend (&Ch, 1, 0x616F646C, 19, 0x6E657773, 1, 0x00007675, 3000000, 2);
  RpmSend (&Ch, 1, 0x616F646C, 19, 0x646D736C, 1, 0x0000616D, 515, 2);
  MmioWrite32 (0xFE805610UL, mWcnDiag[3]); MmioWrite32 (0xFE805600UL, 0xC1000005UL); MemoryFence ();
  /* CXO (clk0 id=0, Enab=1) */
  mWcnDiag[4] = (UINT32)RpmSend (&Ch, 0, 0x306B6C63, 0,  0x62616E45, 1, 0, 0, 1);
  RpmSend (&Ch, 1, 0x306B6C63, 0,  0x62616E45, 1, 0, 0, 1);
  MicroSecondDelay (5000);
  MmioWrite32 (0xFE805614UL, mWcnDiag[4]); MmioWrite32 (0xFE805600UL, 0xC1000006UL); MemoryFence ();
#endif
  (VOID)RegId;
  (VOID)Key;

#ifdef PEP_CLOSE_RPM
  /* Cleanly close rpm_requests SMD channel so Windows QCpep8974.sys gets SMD_EVENT_OPEN (rpm_smd_up) */
  RpmSmdClose (&Ch);
#else
  /* Keep SMD channel open so RPM retains APPS votes across ExitBootServices (no Windows PEP0) */
  (VOID)RpmSmdClose;
#endif
  return St;
}

typedef struct {
  UINT32 Len;
  UINT32 BufOffset;
  UINT32 RespHdrOffset;
  UINT32 Id;
} QCOM_SCM_CMD_HDR;

typedef struct {
  UINT32 Len;
  UINT32 BufOffset;
  UINT32 IsComplete;
} QCOM_SCM_RESP_HDR;

STATIC INT32
QcomScmCall (
  IN  UINT32      SvcId,
  IN  UINT32      CmdId,
  IN  CONST VOID  *CmdBuf,
  IN  UINT32      CmdLen,
  OUT VOID        *RespBuf,
  IN  UINT32      RespLen
  )
{
  /* 4KB-aligned uncached HLOS scratch page (DeviceMemoryMap.h: 0x058E0000..0x05900000) */
  volatile UINT8     *Base = (volatile UINT8 *)(UINTN)0x058E1000UL;
  QCOM_SCM_CMD_HDR   *Cmd  = (QCOM_SCM_CMD_HDR *)(UINTN)Base;
  QCOM_SCM_RESP_HDR  *Rsp;
  UINT32              TotalLen = sizeof (QCOM_SCM_CMD_HDR) + CmdLen + sizeof (QCOM_SCM_RESP_HDR) + RespLen;
  UINT32              ContextId = 0;
  UINT32              CmdAddr = (UINT32)(UINTN)Cmd;
  UINT32              Timeout;
  register UINT32     R0 __asm__("r0");
  register UINT32     R1 __asm__("r1");
  register UINT32     R2 __asm__("r2");

  ZeroMem ((VOID *)(UINTN)Base, 256);
  Cmd->Len           = TotalLen;
  Cmd->BufOffset     = sizeof (QCOM_SCM_CMD_HDR);
  Cmd->RespHdrOffset = sizeof (QCOM_SCM_CMD_HDR) + CmdLen;
  Cmd->Id            = (SvcId << 10) | CmdId;
  if (CmdBuf != NULL && CmdLen > 0) {
    CopyMem ((VOID *)(UINTN)(Base + Cmd->BufOffset), CmdBuf, CmdLen);
  }
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Base, 256);
  MemoryFence ();

  do {
    R0 = 1;
    R1 = (UINT32)(UINTN)&ContextId;
    R2 = CmdAddr;
    __asm__ __volatile__ (
      ".arch_extension sec\n\t"
      "smc #0\n\t"
      : "+r" (R0)
      : "r" (R1), "r" (R2)
      : "r3", "memory"
      );
  } while (R0 == 1);

  if ((INT32)R0 != 0) {
    return (INT32)R0;
  }

  Rsp = (QCOM_SCM_RESP_HDR *)(UINTN)(Base + Cmd->RespHdrOffset);
  for (Timeout = 0; Timeout < 100000; Timeout++) {
    InvalidateDataCacheRange ((VOID *)(UINTN)Base, 256);
    MemoryFence ();
    if (Rsp->IsComplete != 0) {
      break;
    }
  }
  if (RespBuf != NULL && RespLen > 0) {
    CopyMem (RespBuf, (VOID *)(UINTN)((UINT8 *)Rsp + Rsp->BufOffset), RespLen);
  }
  return 0;
}

VOID
InitPeripherals (
  IN VOID
  )
{
  UINT32                Timeout;
  QCOM_PM8X41_PROTOCOL  *Pm8x41 = NULL;
  struct pm8x41_ldo     TouchLdo22 = LDO (PM8x41_LDO22, PLDO_TYPE);

#ifdef AUTO_TWRP_COOKIE
  /* Early-arm IMEM restart_reason = RECOVERY_MODE (TWRP) so even a UEFI hang lands safely in TWRP */
  MmioWrite32 (0xFE80565CUL, 0x77665502UL);
  /* Clear stale live99/C1 IMEM signatures so every boot reports fresh telemetry */
  MmioWrite32 (0xFE8056B0UL, 0x00000000UL);
  MmioWrite32 (0xFE805624UL, 0x00000000UL);
  MemoryFence ();
#endif

  /* Capture previous Windows live display register snapshot from SAFE IMEM (0xFE8055FC..0xFE805657) */
  {
    UINTN s;
    for (s = 0; s < 23; s++) {
      mWinSnap[s] = MmioRead32 (0xFE8055FCUL + (UINT32)(s * 4));
    }
    /* Clear CNT marker slot (+0x604) so next boot proves a fresh snapshot */
    MmioWrite32 (0xFE805604UL, 0x00000000UL);
    MemoryFence ();
  }

  /* Also snapshot UEFI's WORKING display state for 1-to-1 diff vs Windows */
  {
    mUefiDisp[0]  = MmioRead32 (0xFD900104UL); // DISP_INTF_SEL
    mUefiDisp[1]  = MmioRead32 (0xFD904600UL); // DSPP0_OP_MODE
    mUefiDisp[2]  = MmioRead32 (0xFD901E04UL); // RGB0_SRC_XY
    mUefiDisp[3]  = MmioRead32 (0xFD901E10UL); // RGB0_OUT_XY
    mUefiDisp[4]  = MmioRead32 (0xFD901E34UL); // RGB0_UNPACK
    mUefiDisp[5]  = MmioRead32 (0xFD92283CUL); // DSI0_DMA_CTRL
    mUefiDisp[6]  = MmioRead32 (0xFD922848UL); // DSI0_DMA_TX_BASE
    mUefiDisp[7]  = MmioRead32 (0xFD92284CUL); // DSI0_DMA_TX_LEN
    mUefiDisp[8]  = MmioRead32 (0xFD9228A4UL); // DSI0_LANE_CTRL
    mUefiDisp[9]  = MmioRead32 (0xFD9228B0UL); // DSI0_LANE_SWAP
    mUefiDisp[10] = MmioRead32 (0xFD922914UL); // DSI0_EOT_CTRL
    mUefiDisp[11] = MmioRead32 (0xFD922C40UL); // DSI0_PHY_TIM0
    mUefiDisp[12] = MmioRead32 (0xFD922C44UL); // DSI0_PHY_TIM1
    mUefiDisp[13] = MmioRead32 (0xFD922D80UL); // DSI0_PHY_REG0
    mUefiDisp[14] = MmioRead32 (0xFD930028UL); // MMU0_TTBR1
    mUefiDisp[15] = MmioRead32 (0xFD930000UL); // MMU0_CB0_SCTLR (never read Secure CB1 0xFD931000!)
    mUefiDisp[16] = MmioRead32 (0xFD9228A8UL); // DSI0_LANE_STAT
    mUefiDisp[17] = MmioRead32 (0xFD922C70UL); // DSI0_PHY_CTRL0
  }

  // Phase B3: Enable BLSP1 AHB + ensure QUP2 out of reset + configure QUP2 I2C2 RCG (19.2MHz CXO) + CBCR
  MmioOr32    (0xFC400000 + 0x1484, BIT17);  // APCS_CLOCK_BRANCH_ENA_VOTE: gcc_blsp1_ahb_clk
  MmioWrite32 (0xFC400000 + 0x06C0, 0x00000000); // GCC_BLSP1_QUP2_BCR = 0 (out of reset)
  MicroSecondDelay (10);

  // BLSP1_QUP2_I2C_APPS_CFG_RCGR (0x06E4) = 0 (CXO 19.2MHz, div=1, SRC_SEL=0)
  // BLSP1_QUP2_I2C_APPS_CMD_RCGR (0x06E0) |= BIT1 (ROOT_EN) | BIT0 (UPDATE)
  MmioWrite32 (0xFC400000 + 0x06E4, 0x00000000);
  MmioOr32    (0xFC400000 + 0x06E0, BIT1 | BIT0);
  for (Timeout = 0; Timeout < 1000; Timeout++) {
    if ((MmioRead32 (0xFC400000 + 0x06E0) & BIT0) == 0) {
      break;
    }
    MicroSecondDelay (10);
  }

  // Enable GCC_BLSP1_QUP2_I2C_APPS_CBCR (0x06C8) and wait for CLK_OFF (BIT31) == 0
  MmioOr32 (0xFC400000 + 0x06C8, BIT0);
  for (Timeout = 0; Timeout < 1000; Timeout++) {
    if ((MmioRead32 (0xFC400000 + 0x06C8) & BIT31) == 0) {
      break;
    }
    MicroSecondDelay (10);
  }

  // Power on Synaptics S3508 Touch AVDD 3.0V (PM8941 LDO22, num_users=1 in onyx)
  if (!EFI_ERROR (gBS->LocateProtocol (&gQcomPm8x41ProtocolGuid, NULL, (VOID **)&Pm8x41)) && Pm8x41 != NULL) {
    mPm8x41 = Pm8x41;
    Pm8x41->pm8x41_ldo_set_voltage (&TouchLdo22, 3000000);
    Pm8x41->pm8x41_ldo_control (&TouchLdo22, 1);
    MicroSecondDelay (5000);
  }

#ifdef L1_ALS
  /* Light sensor APDS-9921 (I2C 0x53, TLMM10/11, INT TLMM74): vddio = PM8941 LVS1 (EN_CTL 0x18046), vdd = LDO18 1.8V.
   * The chip ACKs at 1.8V (alsprobe, 2026-12-27). Pins idle as inputs with pull-up. */
  if (mPm8x41 != NULL) {
    struct pm8x41_ldo SnsLdo18 = LDO (0x15100, PLDO_TYPE);
    mPm8x41->pm8x41_reg_write (0x18046, 0x80);
    mPm8x41->pm8x41_ldo_set_voltage (&SnsLdo18, 1800000);
    mPm8x41->pm8x41_ldo_control (&SnsLdo18, 1);
    MicroSecondDelay (2000);
  }
  MmioWrite32 (0xFD511000 + 10 * 0x10, 3);
  MmioWrite32 (0xFD511000 + 11 * 0x10, 3);
  MmioWrite32 (0xFD511000 + 74 * 0x10, 3);
#endif
#ifdef A4_CODEC
  /* WCD9320: hold reset (TLMM63) low until the rails are up; MCLK = div_clk1 (CXO/2 = 9.6MHz) on PM8941 GPIO15;
   * SLIMbus pins TLMM70/71 = FUNC_1, 8mA, keeper. Values from the onyx dtb (clkdiv@5b00, gpio@ce00). */
  mA4Tlmm7x = ((MmioRead32 (0xFD511000 + 70 * 0x10) & 0xFFFF) << 16) | (MmioRead32 (0xFD511000 + 71 * 0x10) & 0xFFFF);
  MmioWrite32 (0xFD511004 + 63 * 0x10, 0);
  MmioWrite32 (0xFD511000 + 63 * 0x10, BIT9);
  MmioWrite32 (0xFD511000 + 70 * 0x10, (3 << 6) | (1 << 2) | 2);
  MmioWrite32 (0xFD511000 + 71 * 0x10, (3 << 6) | (1 << 2) | 2);
  if (mPm8x41 != NULL) {
    struct pm8x41_gpio Mclk;
    ZeroMem (&Mclk, sizeof (Mclk));
    Mclk.direction     = PM_GPIO_DIR_OUT;
    Mclk.output_buffer = PM_GPIO_OUT_CMOS;
    Mclk.pull          = PM_GPIO_PULL_RESV_2;   /* 5 = no pull */
    Mclk.vin_sel       = 2;                     /* S3 1.8V */
    Mclk.out_strength  = PM_GPIO_OUT_DRIVE_LOW;
    Mclk.function      = PM_GPIO_FUNC_1;
    mPm8x41->pm8x41_reg_write (0x5B43, 2);
    mPm8x41->pm8x41_gpio_config (15, &Mclk);
  }
#endif
  // Configure TLMM GPIO6 (I2C2 SDA) & GPIO7 (I2C2 SCL) -> FUNC_3, 2mA, PULL_UP
  MmioWrite32 (0xFD511000 + 6 * 0x10, (3 << 2) | 3);
  MmioWrite32 (0xFD511000 + 7 * 0x10, (3 << 2) | 3);

  // Configure TLMM GPIO61 (Touch INT) -> FUNC_0 input, 8mA, PULL_UP
  MmioWrite32 (0xFD511000 + 61 * 0x10, (3 << 6) | 3);

  // Pulse Synaptics S3508 Touch Reset (TLMM GPIO60): FUNC_0, OE, 6mA, PULL_UP
  MmioWrite32 (0xFD511000 + 60 * 0x10, BIT9 | (2 << 6) | 3);
  MmioWrite32 (0xFD511004 + 60 * 0x10, 0);
  MicroSecondDelay (10000);
  MmioWrite32 (0xFD511004 + 60 * 0x10, BIT1);
  MicroSecondDelay (120000);

  // Phase C2: Vote PM8841 S4 (VDD_GFX) + gfx3d_clk_src (200 MHz) + ocmemgx_clk ON via RPM-SMD,
  // then enable MMSSNOC / OCMEM / OXILI_CX / OXILI_GX GDSCs & clocks (MMSS_CC = 0xFD8C0000)
  // so Adreno 330 (0xFDB00000) and MMU3 GFX3D SMMU (0xFDB10000) are fully powered & clocked.
  {
    CONST UINT32 MmBase = 0xFD8C0000;
    UINT32 RpmOpenSt, RpmSmpb4St, RpmClkSt, RpmOcmpSt;
    UINT32 GdscCx, GdscGx, CbcrGx, RbbmId, Ocm0;
    CONST UINT32 GccOcmCbcrs[] = {
      0x0244, // GCC_OCMEM_SYS_NOC_AXI_CBCR
      0x0248, // GCC_OCMEM_NOC_CFG_AHB_CBCR
      0x024C  // GCC_MMSS_NOC_CFG_AHB_CBCR
    };
    CONST UINT32 PreCbcrs[] = {
      0x502C, // MMSS_MISC_AHB_CBCR
      0x5024, // MMSS_MMSSNOC_AHB_CBCR
      0x5028, // MMSS_MMSSNOC_BTO_AHB_CBCR
      0x5064, // MMSS_S0_AXI_CBCR
      0x506C, // MMSS_MMSSNOC_AXI_CBCR
      0x50B4  // OCMEMNOC_CBCR
    };
    UINTN i;

    RpmEnableGfxRails (&RpmOpenSt, &RpmSmpb4St, &RpmClkSt, &RpmOcmpSt);
    mRpmDiag[0] = RpmOpenSt;
    mRpmDiag[1] = RpmSmpb4St;
    mRpmDiag[2] = RpmClkSt;
    mRpmDiag[3] = RpmOcmpSt;

#ifdef SIM1_MODEM
    /* Phase SIM1: Enable GCC clocks required for Q6V5-MSS MBA/MPSS self-auth without PEP0 */
    {
      UINT32 MssTo;
      MmioOr32 (0xFC401484UL, BIT10); /* APCS_CLOCK_BRANCH_ENA_VOTE: gcc_boot_rom_ahb_clk */
      MmioOr32 (0xFC400280UL, BIT0);  /* GCC_MSS_CFG_AHB_CBCR */
      for (MssTo = 0; MssTo < 1000 && (MmioRead32 (0xFC400280UL) & BIT31); MssTo++) { MicroSecondDelay (10); }
      MmioOr32 (0xFC400284UL, BIT0);  /* GCC_MSS_Q6_BIMC_AXI_CBCR */
      for (MssTo = 0; MssTo < 1000 && (MmioRead32 (0xFC400284UL) & BIT31); MssTo++) { MicroSecondDelay (10); }
      MemoryFence ();
    }
#endif

#ifdef M1_SDCARD
    /* MicroSD (SDC2, 0xF98A4000 / 0xF98A4900): enable OEM 2.95V load switch (GPIO 64),
     * SDC2 pads (TLMM 0xFD512048 = 0x1FE4: DATA 10mA/PU, CMD 10mA/PU, CLK 16mA/NP),
     * GCC SDCC2 clocks at 50 MHz (GPLL0/12 = 0x117, matching TWRP & DisableUhsSupport=1),
     * then bring SDCC2 into SDHCI mode, clear PWRCTL, and advertise 50 MHz base clock + 3.0V. */
    {
      UINT32 SdReg, SdCaps = 0, SdClkOff = 1;
      UINT32 SdTo;
      MmioWrite32 (0xFD511000UL + 64 * 0x10, BIT9 | (1 << 6)); /* GPIO 64: FUNC_0, OE, 4mA, NP */
      MmioWrite32 (0xFD511004UL + 64 * 0x10, BIT1);            /* sdcard_2p95_en = HIGH */
      MmioWrite32 (0xFD511000UL + 62 * 0x10, 3);               /* GPIO 62 CD: input, PU */
      MicroSecondDelay (5000);

      SdReg  = MmioRead32 (0xFD512048UL);
      SdReg &= ~0xFFFFUL;
      SdReg |= 0x1FE4UL;
      MmioWrite32 (0xFD512048UL, SdReg);

      /* GCC SDCC2 block reset pulse + AHB branch + 50 MHz APPS RCG + APPS branch */
      MmioWrite32 (0xFC400500UL, BIT0);
      MicroSecondDelay (20);
      MmioWrite32 (0xFC400500UL, 0);
      MicroSecondDelay (20);

      MmioOr32 (0xFC400508UL, BIT0); /* GCC_SDCC2_AHB_CBCR */
      for (SdTo = 0; SdTo < 1000 && (MmioRead32 (0xFC400508UL) & BIT31); SdTo++) { MicroSecondDelay (10); }

      MmioWrite32 (0xFC400514UL, 0x00000117UL); /* GPLL0 (src=1) / 12 = 50 MHz */
      MmioWrite32 (0xFC400518UL, 0);
      MmioWrite32 (0xFC40051CUL, 0);
      MmioWrite32 (0xFC400520UL, 0);
      MmioOr32    (0xFC400510UL, BIT1 | BIT0);  /* ROOT_EN | UPDATE */
      for (SdTo = 0; SdTo < 1000 && (MmioRead32 (0xFC400510UL) & BIT0); SdTo++) { MicroSecondDelay (10); }

      MmioOr32 (0xFC400504UL, BIT0); /* GCC_SDCC2_APPS_CBCR */
      for (SdTo = 0; SdTo < 1000 && (MmioRead32 (0xFC400504UL) & BIT31); SdTo++) { MicroSecondDelay (10); }
      MemoryFence ();

      SdClkOff = ((MmioRead32 (0xFC400504UL) | MmioRead32 (0xFC400508UL)) & BIT31) ? 1UL : 0UL;
      if (SdClkOff == 0) {
        /* Core SW reset before entering SDHCI mode */
        MmioOr32 (0xF98A4000UL, BIT7);
        for (SdTo = 0; SdTo < 1000 && (MmioRead32 (0xF98A4000UL) & BIT7); SdTo++) { MicroSecondDelay (10); }
        MmioWrite32 (0xF98A4A0CUL, 0x00000A1CUL);               /* HC_VENDOR_FUNC */
        MmioWrite32 (0xF98A4078UL, BIT0);                       /* MCI_HC_MODE: HC_MODE_EN */
        MmioOr32    (0xF98A4078UL, BIT13);                      /* FF_CLK_SW_RST_DIS */
        MmioWrite8  (0xF98A492FUL, BIT0);                       /* SDHCI SW_RESET_ALL */
        for (SdTo = 0; SdTo < 1000 && (MmioRead8 (0xF98A492FUL) & BIT0); SdTo++) { MicroSecondDelay (10); }

        SdReg = MmioRead32 (0xF98A40DCUL);                      /* PWRCTL_STATUS */
        MmioWrite32 (0xF98A40E4UL, SdReg);                      /* PWRCTL_CLEAR */
        if (SdReg & (BIT0 | BIT1)) MmioOr32 (0xF98A40E8UL, BIT0);
        if (SdReg & (BIT2 | BIT3)) MmioOr32 (0xF98A40E8UL, BIT2);

        SdCaps = MmioRead32 (0xF98A4940UL);                     /* SDHCI_CAPS1 */
        /* Advertise 50 MHz base clock (matching 0x117) + 3.0V support (BIT25) */
        MmioWrite32 (0xF98A4A1CUL, (SdCaps & ~0x0000FF00UL) | (50UL << 8) | 0x02000000UL);
        SdCaps = MmioRead32 (0xF98A4940UL);
      }
      MmioWrite32 (0xFE80563CUL, 0x5D000000UL | ((mM1Fail & 3UL) << 20) | (SdClkOff << 18) |
                   ((MmioRead32 (0xFD511004UL + 62 * 0x10) & 1UL) << 17) |
                   ((MmioRead32 (0xFD511004UL + 64 * 0x10) & 1UL) << 16) |
                   ((SdCaps >> 8) & 0xFFFFUL));
      MemoryFence ();
    }
#endif

    MmioOr32 (0xFC400000 + 0x1484, BIT18); // APCS_CLOCK_BRANCH_ENA_VOTE: gcc_ocmem_sys_noc_axi_clk
    for (i = 0; i < ARRAY_SIZE (GccOcmCbcrs); i++) {
      MmioOr32 (0xFC400000 + GccOcmCbcrs[i], BIT0);
      for (Timeout = 0; Timeout < 1000; Timeout++) {
        if ((MmioRead32 (0xFC400000 + GccOcmCbcrs[i]) & BIT31) == 0) {
          break;
        }
        MicroSecondDelay (10);
      }
    }

    // Ensure OCMEMNOC_CMD_RCGR (0x5090) root clock is running (CXO if currently off)
    if ((MmioRead32 (MmBase + 0x5090) & BIT31) != 0) {
      MmioWrite32 (MmBase + 0x5094, 0x00000000);
      MmioOr32 (MmBase + 0x5090, BIT1 | BIT0);
      for (Timeout = 0; Timeout < 1000; Timeout++) {
        if ((MmioRead32 (MmBase + 0x5090) & BIT0) == 0) {
          break;
        }
        MicroSecondDelay (10);
      }
    }

    for (i = 0; i < ARRAY_SIZE (PreCbcrs); i++) {
      MmioOr32 (MmBase + PreCbcrs[i], BIT0);
      for (Timeout = 0; Timeout < 1000; Timeout++) {
        if ((MmioRead32 (MmBase + PreCbcrs[i]) & BIT31) == 0) {
          break;
        }
        MicroSecondDelay (10);
      }
    }

    // 1. Enable gdsc_oxili_cx (0xFD8C4034): clear SW_COLLAPSE (BIT0), poll PWR_ON (BIT31)
    MmioAnd32 (MmBase + 0x4034, ~BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x4034) & BIT31) != 0) {
        break;
      }
      MicroSecondDelay (10);
    }

    // 2. Enable OXILICX_AHB_CBCR (0x403C) & OXILICX_AXI_CBCR (0x4038)
    MmioOr32 (MmBase + 0x403C, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x403C) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }
    MmioOr32 (MmBase + 0x4038, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x4038) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }

    // 3. Enable gdsc_oxili_gx (0xFD8C4024): clear SW_COLLAPSE (BIT0), poll PWR_ON (BIT31)
    MmioAnd32 (MmBase + 0x4024, ~BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x4024) & BIT31) != 0) {
        break;
      }
      MicroSecondDelay (10);
    }

    // 4. Enable OXILI_GFX3D_CBCR (0x4028) & OXILI_OCMEMGX_CBCR (0x402C)
    MmioOr32 (MmBase + 0x4028, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x4028) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }
    MmioOr32 (MmBase + 0x402C, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x402C) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }

    // 4b. Enable OCMEMCX_OCMEMNOC_CBCR (0x4058) & OCMEMCX_AHB_CBCR (0x405C) AFTER GDSCs are ON
    MmioOr32 (MmBase + 0x4058, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x4058) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }
    MmioOr32 (MmBase + 0x405C, BIT0);
    for (Timeout = 0; Timeout < 1000; Timeout++) {
      if ((MmioRead32 (MmBase + 0x405C) & BIT31) == 0) {
        break;
      }
      MicroSecondDelay (10);
    }

    // 5. Unlock OCMEM CSR via TZ SCM (onyx ocmem.c: ocmem_restore_sec_program(OCMEM_SECURE_DEV_ID=5)),
    //    lock 1MB OCMEM for Adreno 330 (TZ_GRAPHICS=1), power ON Region 0 & Region 1 SRAM macros
    //    (0xFDD0003C/0xFDD00040: 0x4444 -> 0x6666 -> 0x2222 per ocmem_core.c commit_region_staging),
    //    and restore sec cfg for mdp_iommu (sec_id=1).
    {
      UINT32 SecCfg[2]  = { 5, 0 };          // OCMEM_SECURE_DEV_ID = 5
#ifdef SIM1_MODEM
      /* Move 88KB OCMEM PTBL out of Modem 0x08000000..0x0D100000 into free 16MB-aligned Hole #1 @ 0x06000000 */
      UINT32 PtblCfg[3] = { 0x06000000, 0x00016000, 0 };
#else
      UINT32 PtblCfg[3] = { 0x0D000000, 0x00016000, 0 }; // 16MB-aligned NoHob PIL carveout, 88KB PTBL
#endif
      UINT32 MdpCfg[2]  = { 1, 0 };          // mdp_iommu sec_id = 1
      UINT32 LockReq[3] = { 1, 0, 0x100000 };// TZ_GRAPHICS = 1, offset = 0, size = 1MB
      UINT32 ScmRet     = 0xEEEEEEEE;
      UINT32 PtblRet    = 0xEEEEEEEE;
      UINT32 MdpRet     = 0xEEEEEEEE;
      INT32  ScmRc      = QcomScmCall (12, 2, SecCfg, sizeof (SecCfg), &ScmRet, sizeof (ScmRet));
      INT32  PtblRc     = QcomScmCall (12, 4, PtblCfg, sizeof (PtblCfg), &PtblRet, sizeof (PtblRet));
      INT32  MdpRc      = QcomScmCall (12, 2, MdpCfg, sizeof (MdpCfg), &MdpRet, sizeof (MdpRet));
      (VOID)PtblRc;
      (VOID)PtblRet;
      UINT32 OcmVers    = 0xDEAD0001;
      UINT32 Pscgc0     = 0xDEAD0002;
      UINT32 Pscgc1     = 0xDEAD0003;
      UINT32 PscgcSt    = 0xDEAD0004;
      INT32  LockRc     = -99;
      UINT32 Reg, m, Cur;

      if (ScmRc == 0 && ScmRet == 0) {
        OcmVers = MmioRead32 (0xFDD00000);
        LockRc  = QcomScmCall (15, 1, LockReq, sizeof (LockReq), NULL, 0);
        /* Power ON Region 0 (0xFDD0003C) & Region 1 (0xFDD00040) = 1MB OCMEM SRAM for Adreno 330 */
        for (Reg = 0; Reg < 2; Reg++) {
          UINT32 Addr = 0xFDD0003CUL + Reg * 4;
          for (m = 0; m < 4; m++) {
            Cur = MmioRead32 (Addr);
            MmioWrite32 (Addr, Cur | (0x6UL << (m * 4)));
            MemoryFence ();
            (VOID)MmioRead32 (Addr);
            Cur = MmioRead32 (Addr);
            MmioWrite32 (Addr, Cur ^ (0x4UL << (m * 4)));
            MemoryFence ();
            (VOID)MmioRead32 (Addr);
          }
        }
        Pscgc0  = MmioRead32 (0xFDD0003C);
        Pscgc1  = MmioRead32 (0xFDD00040);
        PscgcSt = MmioRead32 (0xFDD00038);
      }

      /* Program kgsl_iommu (MMU3, 0xFDB10000) BFB registers from OnePlus X msm8974-v2-iommu.dtsi */
      {
        CONST UINT32 BfbRegs[] = { 0x204c, 0x2050, 0x2514, 0x2540, 0x256c, 0x20ac, 0x215c, 0x220c, 0x2314, 0x2394, 0x2414, 0x2008 };
        CONST UINT32 BfbData[] = { 0x3,    0x0,    0x4,    0x10,   0x0,    0x0,    0x0,    0x20,   0x0,    0x1,    0x81,   0x0    };
        UINTN b;
        for (b = 0; b < ARRAY_SIZE (BfbRegs); b++) {
          MmioWrite32 (0xFDB10000UL + BfbRegs[b], BfbData[b]);
        }
        MemoryFence ();
      }

      /* Program mdp_iommu (MMU0, 0xFD928000) 18 BFB registers from OnePlus X msm8974-v2-iommu.dtsi */
      if (MdpRc == 0) {
        CONST UINT32 MdpBfbRegs[] = {
          0x204c, 0x2050, 0x2514, 0x2540, 0x256c, 0x20ac, 0x215c, 0x220c, 0x2314,
          0x2394, 0x2414, 0x2008, 0x200c, 0x2010, 0x2014, 0x2018, 0x201c, 0x2020
        };
        CONST UINT32 MdpBfbData[] = {
          0xffffffff, 0x0,    0x4,    0x10,   0x0,    0x6800, 0x6221, 0x16231, 0x0,
          0x34,       0x74,   0x0,    0x0,    0x0,    0x0,    0x0,    0x0,     0x0
        };
        UINTN b;
        for (b = 0; b < ARRAY_SIZE (MdpBfbRegs); b++) {
          MmioWrite32 (0xFD928000UL + MdpBfbRegs[b], MdpBfbData[b]);
        }
        MemoryFence ();
      }

#ifdef CAM1_REAR
      /* Phase CAM1 (Rear 13MP Samsung S5K3M2, CSID0/CSIPHY0/CCI0/VFE/JPEG/MMU1/MMU2):
       * Configure TLMM pins, MMSS_CC CAMSS RCGs, VFE & JPEG GDSCs, CAMSS CBCRs, and MMU1/MMU2 BFBs. */
      {
        UINT32 CTo, CamStat = 0xCA100000UL;
        CONST UINT32 CamPreCbcrs[] = {
          0x3484, // CAMSS_TOP_AHB_CBCR
          0x3224, // CAMSS_ISPIF_AHB_CBCR
          0x3494, // CAMSS_MICRO_AHB_CBCR
          0x3348, // CAMSS_CCI_CCI_AHB_CBCR
          0x30BC, // CAMSS_CSI0_AHB_CBCR
          0x3128, // CAMSS_CSI1_AHB_CBCR
          0x3188, // CAMSS_CSI2_AHB_CBCR
          0x31E8  // CAMSS_CSI3_AHB_CBCR
        };
        CONST UINT32 CamCsiCbcrs[] = {
          0x3344, // CAMSS_CCI_CCI_CBCR
          0x3384, // CAMSS_MCLK0_CBCR
          0x3024, // CAMSS_PHY0_CSI0PHYTIMER_CBCR
          0x3054, // CAMSS_PHY1_CSI1PHYTIMER_CBCR
          0x3084, // CAMSS_PHY2_CSI2PHYTIMER_CBCR
          0x30B4, // CAMSS_CSI0_CBCR
          0x30C4, // CAMSS_CSI0PHY_CBCR
          0x30D4, // CAMSS_CSI0RDI_CBCR
          0x30E4, // CAMSS_CSI0PIX_CBCR
          0x3124, // CAMSS_CSI1_CBCR
          0x3134, // CAMSS_CSI1PHY_CBCR
          0x3144, // CAMSS_CSI1RDI_CBCR
          0x3154, // CAMSS_CSI1PIX_CBCR
          0x3184, // CAMSS_CSI2_CBCR
          0x3194, // CAMSS_CSI2PHY_CBCR
          0x31A4, // CAMSS_CSI2RDI_CBCR
          0x31B4, // CAMSS_CSI2PIX_CBCR
          0x31E4, // CAMSS_CSI3_CBCR
          0x31F4, // CAMSS_CSI3PHY_CBCR
          0x3204, // CAMSS_CSI3RDI_CBCR
          0x3214  // CAMSS_CSI3PIX_CBCR
        };
        CONST UINT32 CamVfeCbcrs[] = {
          0x36B8, // CAMSS_VFE_VFE_AHB_CBCR
          0x36BC, // CAMSS_VFE_VFE_AXI_CBCR
          0x36C0, // CAMSS_VFE_VFE_OCMEMNOC_CBCR
          0x36A8, // CAMSS_VFE_VFE0_CBCR
          0x36AC, // CAMSS_VFE_VFE1_CBCR
          0x36B4, // CAMSS_VFE_CPP_AHB_CBCR
          0x36B0, // CAMSS_VFE_CPP_CBCR
          0x3704, // CAMSS_CSI_VFE0_CBCR
          0x3714  // CAMSS_CSI_VFE1_CBCR
        };
        CONST UINT32 CamJpegCbcrs[] = {
          0x35B4, // CAMSS_JPEG_JPEG_AHB_CBCR
          0x35B8, // CAMSS_JPEG_JPEG_AXI_CBCR
          0x35BC, // CAMSS_JPEG_JPEG_OCMEMNOC_CBCR
          0x35A8, // CAMSS_JPEG_JPEG0_CBCR
          0x35AC  // CAMSS_JPEG_JPEG1_CBCR
        };
        CONST UINT32 VfeBfbRegs[] = {
          0x204c, 0x2050, 0x2514, 0x2540, 0x256c, 0x2314, 0x2394, 0x2414, 0x20ac,
          0x215c, 0x220c, 0x2008, 0x200c, 0x2010, 0x2014, 0x2018, 0x201c, 0x2020
        };
        CONST UINT32 VfeBfbData[] = {
          0xffffffff, 0x0, 0x4, 0x8, 0x0, 0x0, 0x20, 0x78, 0x0,
          0x3c08, 0xb41e, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0, 0x0
        };
        CONST UINT32 JpegBfbRegs[] = {
          0x204c, 0x2050, 0x2514, 0x2540, 0x256c, 0x2314, 0x2394, 0x2414,
          0x20ac, 0x215c, 0x220c, 0x2008, 0x200c, 0x2010, 0x2014
        };
        CONST UINT32 JpegBfbData[] = {
          0xffff, 0x0, 0x4, 0x4, 0x0, 0x0, 0x10, 0x50,
          0x0, 0x2804, 0x9614, 0x0, 0x0, 0x0, 0x0
        };
        UINTN ci;

        /* 1. TLMM pins (onyx board-8974-gpiomux.c): MCLK0=15, CCI0_SDA=19, CCI0_SCL=20 (FUNC_1, 2mA, NP)
         *    CAM_VDIG0=57 (OUT LOW), CAM_RESET0=90 (OUT LOW) — sensor driver drives HIGH via CAMP GpioIo #1/#0 */
        MmioWrite32 (0xFD511000UL + 15 * 0x10UL, (1U << 2));
        MmioWrite32 (0xFD511000UL + 19 * 0x10UL, (1U << 2));
        MmioWrite32 (0xFD511000UL + 20 * 0x10UL, (1U << 2));
        MmioWrite32 (0xFD511004UL + 57 * 0x10UL, 0);
        MmioWrite32 (0xFD511000UL + 57 * 0x10UL, BIT9);
        MmioWrite32 (0xFD511004UL + 90 * 0x10UL, 0);
        MmioWrite32 (0xFD511000UL + 90 * 0x10UL, BIT9);

        /* Ensure GPLL0 is voted ON before programming gpll0-sourced CAMSS RCGs */
        MmioOr32 (0xFC400000UL + 0x1480UL, BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (0xFC400000UL + 0x001CUL) & BIT17) == 0; CTo++) { MicroSecondDelay (10); }

        /* 2. Program RCGs: CCI=19.2MHz(CXO), MCLK0=24MHz(gpll0/5*1/5), CSI0 & PHY0TIMER=100MHz(gpll0/6),
         *    VFE0/1=200MHz(gpll0/3), CPP=150MHz(gpll0/4), JPEG0/1=200MHz(gpll0/3) */
        /* CCI_CMD_RCGR (0x3300): CXO 19.2 MHz */
        MmioWrite32 (MmBase + 0x3304UL, 0x00000000UL);
        MmioOr32    (MmBase + 0x3300UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3300UL) & BIT0); CTo++) { MicroSecondDelay (10); }

        /* MCLK0_CMD_RCGR (0x3360): F_MM(24000000, gpll0, 5, 1, 5) -> CFG=0x2509, M=1, N=0xFB, D=0xFA */
        MmioWrite32 (MmBase + 0x3368UL, 0x00000001UL);
        MmioWrite32 (MmBase + 0x336CUL, 0x000000FBUL);
        MmioWrite32 (MmBase + 0x3370UL, 0x000000FAUL);
        MmioWrite32 (MmBase + 0x3364UL, 0x00002509UL);
        MmioOr32    (MmBase + 0x3360UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3360UL) & BIT0); CTo++) { MicroSecondDelay (10); }

        /* CSI0/1/2 PHYTIMER (0x3000/0x3030/0x3060) & CSI0/1/2/3 (0x3090/0x3100/0x3160/0x31C0): gpll0 / 6 = 100 MHz (0x50B)
         * NOTE: ISPIF_RST_CMD_0/1 (0x000F1FFF/0x000F1FF9) resets ALL 4 CSI clock domains — all 4 must run or ISPIF reset times out! */
        {
          CONST UINT32 CsiRcgrs[] = { 0x3000, 0x3030, 0x3060, 0x3090, 0x3100, 0x3160, 0x31C0 };
          for (ci = 0; ci < ARRAY_SIZE (CsiRcgrs); ci++) {
            MmioWrite32 (MmBase + CsiRcgrs[ci] + 4UL, 0x0000050BUL);
            MmioOr32    (MmBase + CsiRcgrs[ci], BIT1 | BIT0);
            for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + CsiRcgrs[ci]) & BIT0); CTo++) { MicroSecondDelay (10); }
          }
        }

        /* VFE0 (0x3600) & VFE1 (0x3620): gpll0 / 3 = 200 MHz (0x505); CPP (0x3640): gpll0 / 4 = 150 MHz (0x507) */
        MmioWrite32 (MmBase + 0x3604UL, 0x00000505UL);
        MmioOr32    (MmBase + 0x3600UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3600UL) & BIT0); CTo++) { MicroSecondDelay (10); }
        MmioWrite32 (MmBase + 0x3624UL, 0x00000505UL);
        MmioOr32    (MmBase + 0x3620UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3620UL) & BIT0); CTo++) { MicroSecondDelay (10); }
        MmioWrite32 (MmBase + 0x3644UL, 0x00000507UL);
        MmioOr32    (MmBase + 0x3640UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3640UL) & BIT0); CTo++) { MicroSecondDelay (10); }

        /* JPEG0 (0x3500) & JPEG1 (0x3520): gpll0 / 3 = 200 MHz (0x505) */
        MmioWrite32 (MmBase + 0x3504UL, 0x00000505UL);
        MmioOr32    (MmBase + 0x3500UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3500UL) & BIT0); CTo++) { MicroSecondDelay (10); }
        MmioWrite32 (MmBase + 0x3524UL, 0x00000505UL);
        MmioOr32    (MmBase + 0x3520UL, BIT1 | BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x3520UL) & BIT0); CTo++) { MicroSecondDelay (10); }

        /* 3. Enable CAMSS AHB & CSI0/CCI/MCLK0 branches */
        for (ci = 0; ci < ARRAY_SIZE (CamPreCbcrs); ci++) {
          MmioOr32 (MmBase + CamPreCbcrs[ci], BIT0);
          for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + CamPreCbcrs[ci]) & BIT31); CTo++) { MicroSecondDelay (10); }
        }
        for (ci = 0; ci < ARRAY_SIZE (CamCsiCbcrs); ci++) {
          MmioOr32 (MmBase + CamCsiCbcrs[ci], BIT0);
          for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + CamCsiCbcrs[ci]) & BIT31); CTo++) { MicroSecondDelay (10); }
        }

        /* 4. Enable gdsc_vfe (0xFD8C36A4) & VFE/CPP branches */
        MmioAnd32 (MmBase + 0x36A4UL, ~BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x36A4UL) & BIT31) == 0; CTo++) { MicroSecondDelay (10); }
        for (ci = 0; ci < ARRAY_SIZE (CamVfeCbcrs); ci++) {
          MmioOr32 (MmBase + CamVfeCbcrs[ci], BIT0);
          for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + CamVfeCbcrs[ci]) & BIT31); CTo++) { MicroSecondDelay (10); }
        }

        /* 5. Enable gdsc_jpeg (0xFD8C35A4) & JPEG branches */
        MmioAnd32 (MmBase + 0x35A4UL, ~BIT0);
        for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + 0x35A4UL) & BIT31) == 0; CTo++) { MicroSecondDelay (10); }
        for (ci = 0; ci < ARRAY_SIZE (CamJpegCbcrs); ci++) {
          MmioOr32 (MmBase + CamJpegCbcrs[ci], BIT0);
          for (CTo = 0; CTo < 1000 && (MmioRead32 (MmBase + CamJpegCbcrs[ci]) & BIT31); CTo++) { MicroSecondDelay (10); }
        }
        MemoryFence ();

        /* 6. Program non-secure vfe_iommu (MMU1, 0xFDA44000) & jpeg_iommu (MMU2, 0xFDA64000) BFBs */
        if ((MmioRead32 (MmBase + 0x36A4UL) & BIT31) != 0) {
          CamStat |= BIT0;
          for (ci = 0; ci < ARRAY_SIZE (VfeBfbRegs); ci++) {
            MmioWrite32 (0xFDA44000UL + VfeBfbRegs[ci], VfeBfbData[ci]);
          }
          if (MmioRead32 (0xFDA44020UL) != 0) CamStat |= BIT4;
        }
        if ((MmioRead32 (MmBase + 0x35A4UL) & BIT31) != 0) {
          CamStat |= BIT1;
          for (ci = 0; ci < ARRAY_SIZE (JpegBfbRegs); ci++) {
            MmioWrite32 (0xFDA64000UL + JpegBfbRegs[ci], JpegBfbData[ci]);
          }
          if (MmioRead32 (0xFDA64020UL) != 0) CamStat |= BIT5;
        }
        if ((MmioRead32 (MmBase + 0x3344UL) & BIT31) == 0) CamStat |= BIT2; // CCI ON
        if ((MmioRead32 (MmBase + 0x3384UL) & BIT31) == 0) CamStat |= BIT3; // MCLK0 ON
        if ((MmioRead32 (MmBase + 0x30B4UL) & BIT31) == 0) CamStat |= BIT6; // CSI0 ON
        if ((MmioRead32 (MmBase + 0x36A8UL) & BIT31) == 0) CamStat |= BIT7; // VFE0 ON
        if ((MmioRead32 (MmBase + 0x35A8UL) & BIT31) == 0) CamStat |= BIT8; // JPEG0 ON
        CamStat |= ((mCamRpmFail & 0xFU) << 16);

        /* 7. Power up S5K3M2 (s5k3m2.c exact sequence) & full PMIC/GPIO/CCI0/BitBang diagnostics */
        {
          UINTN  CciBase = 0xFDA0C000UL;
          UINT32 IrqSt = 0, RstIrq = 0, CurCnt;
          UINT32 Sids[4] = { 0x2DU, 0x10U, 0x50U, 0x0CU }; // 0x5A (S5K3M2), 0x20 (alt), 0xA0 (EEPROM), 0x18 (DW9714)
          UINT32 CciIrq[4] = {0}, CciLvl[4] = {0}, CciRaw[4] = {0};
          UINT32 CciScan[4] = {0}, BbScan[4] = {0};
          UINT32 PmL17 = 0, PmLvs3 = 0, PmL23 = 0, PmL12 = 0, PmS3 = 0, PmLvs1 = 0;
          UINT32 TopVer, CsidVer, CciVer, MclkRcgr, MclkCbcr, CciCbcr, CciAhb;
          UINT32 IspifVer = 0, IspifRst0 = 0, IspifRst1 = 0, Vfe0Ver = 0;
          UINT32 G19InNp, G20InNp, G19Cfg, G20Cfg, G57Io, G90Io;
          UINT16 BbS5k = 0xFFFF, BbEep = 0xFFFF;
          UINT32 BbS5kAck = 0, BbEepAck = 0;
          UINT32 si, addr;

          /* MCLK0 already running 24MHz, L17/LVS3/L23 ON; drive VDIG0 (GPIO 57) HIGH -> 5ms -> RESET0 (GPIO 90) HIGH -> 15ms */
          MicroSecondDelay (10000);
          MmioWrite32 (0xFD511004UL + 57 * 0x10UL, BIT1);
          MmioWrite32 (0xFD511000UL + 57 * 0x10UL, BIT9);
          MicroSecondDelay (5000);
          MmioWrite32 (0xFD511004UL + 90 * 0x10UL, BIT1);
          MmioWrite32 (0xFD511000UL + 90 * 0x10UL, BIT9);
          MicroSecondDelay (20000);
          MemoryFence ();

          /* Read PM8941 SPMI slave 1 regulator STATUS1/EN_CTL/VSET */
          if (mPm8x41 != NULL && mPm8x41->pm8x41_reg_read != NULL) {
            PmL17  = ((UINT32)mPm8x41->pm8x41_reg_read (0x15008) << 24) | ((UINT32)mPm8x41->pm8x41_reg_read (0x15046) << 16) |
                     ((UINT32)mPm8x41->pm8x41_reg_read (0x15041) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x15040);
            PmLvs3 = ((UINT32)mPm8x41->pm8x41_reg_read (0x18208) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x18246);
            PmL23  = ((UINT32)mPm8x41->pm8x41_reg_read (0x15608) << 24) | ((UINT32)mPm8x41->pm8x41_reg_read (0x15646) << 16) |
                     ((UINT32)mPm8x41->pm8x41_reg_read (0x15641) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x15640);
            PmL12  = ((UINT32)mPm8x41->pm8x41_reg_read (0x14B08) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x14B46);
            PmS3   = ((UINT32)mPm8x41->pm8x41_reg_read (0x11A08) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x11A46);
            PmLvs1 = ((UINT32)mPm8x41->pm8x41_reg_read (0x18008) << 8)  |  (UINT32)mPm8x41->pm8x41_reg_read (0x18046);
          }

          /* Check CAMSS/CSID0/CCI/ISPIF/VFE0 HW versions & clocks + verify ISPIF global reset completes */
          TopVer   = MmioRead32 (0xFDA00000UL);
          CsidVer  = MmioRead32 (0xFDA08000UL);
          CciVer   = MmioRead32 (CciBase + 0x0000UL);
          IspifVer = MmioRead32 (0xFDA0A000UL);
          Vfe0Ver  = MmioRead32 (0xFDA10000UL);
          MmioWrite32 (0xFDA0A230UL, 0xFFFFFFFFUL);
          MmioWrite32 (0xFDA0A430UL, 0xFFFFFFFFUL);
          MmioWrite32 (0xFDA0A01CUL, 1U);
          MmioWrite32 (0xFDA0A208UL, 0x08000000UL);
          MmioWrite32 (0xFDA0A408UL, 0x08000000UL);
          MmioWrite32 (0xFDA0A008UL, 0x000F1FFFUL);
          MmioWrite32 (0xFDA0A00CUL, 0x000F1FF9UL);
          for (CTo = 0; CTo < 2000; CTo++) {
            IspifRst0 = MmioRead32 (0xFDA0A20CUL);
            IspifRst1 = MmioRead32 (0xFDA0A40CUL);
            if (((IspifRst0 & 0x08000000UL) != 0) && ((IspifRst1 & 0x08000000UL) != 0)) {
              CamStat |= BIT14;
              break;
            }
            MicroSecondDelay (10);
          }
          MmioWrite32 (0xFDA0A230UL, 0xFFFFFFFFUL);
          MmioWrite32 (0xFDA0A430UL, 0xFFFFFFFFUL);
          MmioWrite32 (0xFDA0A01CUL, 1U);
          MmioWrite32 (0xFDA0A208UL, 0U);
          MmioWrite32 (0xFDA0A408UL, 0U);
          MclkRcgr = MmioRead32 (MmBase + 0x3360UL);
          MclkCbcr = MmioRead32 (MmBase + 0x3384UL);
          CciCbcr  = MmioRead32 (MmBase + 0x3344UL);
          CciAhb   = MmioRead32 (MmBase + 0x3348UL);

          /* Check physical I2C pull-ups on GPIO 19 (SDA0) & GPIO 20 (SCL0) as NO_PULL inputs */
          CamBbRelease (19);
          CamBbRelease (20);
          MicroSecondDelay (50);
          G19InNp = MmioRead32 (0xFD511004UL + 19 * 0x10UL);
          G20InNp = MmioRead32 (0xFD511004UL + 20 * 0x10UL);
          G57Io   = MmioRead32 (0xFD511004UL + 57 * 0x10UL);
          G90Io   = MmioRead32 (0xFD511004UL + 90 * 0x10UL);

          /* Bit-bang I2C check on GPIO 19/20 (proves electrical bus & sensor presence independent of CCI!) */
          BbS5kAck = CamBbRead16 (0x2DU, 0x0000U, &BbS5k);
          BbEepAck = CamBbRead16 (0x50U, 0x0000U, &BbEep);
          for (addr = 0x08U; addr <= 0x77U; addr++) {
            CamBbStart ();
            if (CamBbWrByte ((UINT8)(addr << 1))) {
              BbScan[addr >> 5] |= (1U << (addr & 31U));
            }
            CamBbStop ();
          }

          /* Restore GPIO 19 & 20 to CCI0 FUNC_1 (0x4) */
          MmioWrite32 (0xFD511000UL + 19 * 0x10UL, (1U << 2));
          MmioWrite32 (0xFD511000UL + 20 * 0x10UL, (1U << 2));
          MemoryFence ();
          MicroSecondDelay (50);
          G19Cfg = MmioRead32 (0xFD511000UL + 19 * 0x10UL);
          G20Cfg = MmioRead32 (0xFD511000UL + 20 * 0x10UL);

          /* Reset CCI0 (poll BIT24 = 0x01000000 RST_DONE_ACK!) */
          MmioWrite32 (CciBase + 0x0C04UL, 0x7FFF7FF7UL);
          MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
          MmioWrite32 (CciBase + 0x0C00UL, 1U);
          MmioWrite32 (CciBase + 0x0004UL, 0x0F73F3F7UL);
          for (CTo = 0; CTo < 2000; CTo++) {
            RstIrq = MmioRead32 (CciBase + 0x0C0CUL);
            if ((RstIrq & 0x01000000UL) != 0) {
              CamStat |= BIT9;
              break;
            }
            MicroSecondDelay (10);
          }
          MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
          MmioWrite32 (CciBase + 0x0C00UL, 1U);

          /* Configure CCI Master 0 for 100kHz I2C (a6_fdt_0.dts i2c_standard_mode) + clear MM/SYNC cfg (matches qccamplatform 0x404e32) */
          MmioWrite32 (CciBase + 0x0010UL, 0U);
          MmioWrite32 (CciBase + 0x0014UL, 0U);
          MmioWrite32 (CciBase + 0x0018UL, 0U);
          MmioWrite32 (CciBase + 0x0100UL, (78U << 16) | 114U);
          MmioWrite32 (CciBase + 0x0104UL, (28U << 16) | 28U);
          MmioWrite32 (CciBase + 0x0108UL, (10U << 16) | 77U);
          MmioWrite32 (CciBase + 0x010CUL, 118U);
          MmioWrite32 (CciBase + 0x0110UL, (0U << 8) | (6U << 4) | 1U);
          MemoryFence ();

          /* Probe 4 targets with EXACT qccamplatform 0x4043b0 CCI_I2C_READ_CMD = 10U (0xA) and EXEC_WORD_CNT = CurCnt - 1 (4)! */
          for (si = 0; si < 4; si++) {
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
            MmioWrite32 (CciBase + 0x0310UL, 1U | (Sids[si] << 4));             // SET_PARAM(sid7)
            MmioWrite32 (CciBase + 0x0310UL, 6U);                               // LOCK
            MmioWrite32 (CciBase + 0x0310UL, 11U | (2U << 4));                  // WRITE_DISABLE_P (2B addr 0x0000)
            MmioWrite32 (CciBase + 0x0310UL, 10U | (2U << 4));                  // READ (2 bytes, cmd=0xA!)
            MmioWrite32 (CciBase + 0x0310UL, 7U);                               // UNLOCK
            CurCnt = MmioRead32 (CciBase + 0x0304UL) & 0x7FU;
            MmioWrite32 (CciBase + 0x0300UL, (CurCnt > 0) ? (CurCnt - 1U) : 0U);
            MmioWrite32 (CciBase + 0x0008UL, 1U);
            IrqSt = 0;
            for (CTo = 0; CTo < 3000; CTo++) {
              IrqSt = MmioRead32 (CciBase + 0x0C0CUL);
              if ((IrqSt & 0x18000EE7UL) != 0) break;
              MicroSecondDelay (10);
            }
            CciIrq[si] = IrqSt;
            CciLvl[si] = (MmioRead32 (CciBase + 0x011CUL) & 7U) | ((MmioRead32 (CciBase + 0x0304UL) & 0xFU) << 4);
            CciRaw[si] = MmioRead32 (CciBase + 0x0118UL);
            if ((IrqSt & 1U) != 0 && (IrqSt & 0x18000000UL) == 0) {
              if (si == 0) CamStat |= BIT10;
              if (si == 2) CamStat |= BIT11;
            }
            /* Reset M0 cleanly between probes */
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
            MmioWrite32 (CciBase + 0x0004UL, 0x000003F1UL);
            for (CTo = 0; CTo < 1000 && (MmioRead32 (CciBase + 0x0C0CUL) & 0x01000000UL) == 0; CTo++) { MicroSecondDelay (10); }
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
          }

          /* Quick 7-bit CCI0 M0 scan (0x08..0x77) using READ(1) (cmd=0xA) and CurCnt-1 */
          for (addr = 0x08U; addr <= 0x77U; addr++) {
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
            MmioWrite32 (CciBase + 0x0310UL, 1U | (addr << 4));
            MmioWrite32 (CciBase + 0x0310UL, 6U);
            MmioWrite32 (CciBase + 0x0310UL, 10U | (1U << 4));
            MmioWrite32 (CciBase + 0x0310UL, 7U);
            CurCnt = MmioRead32 (CciBase + 0x0304UL) & 0x7FU;
            MmioWrite32 (CciBase + 0x0300UL, (CurCnt > 0) ? (CurCnt - 1U) : 0U);
            MmioWrite32 (CciBase + 0x0008UL, 1U);
            IrqSt = 0;
            for (CTo = 0; CTo < 1500; CTo++) {
              IrqSt = MmioRead32 (CciBase + 0x0C0CUL);
              if ((IrqSt & 0x18000EE7UL) != 0) break;
              MicroSecondDelay (10);
            }
            if ((IrqSt & 1U) != 0 && (IrqSt & 0x18000000UL) == 0) {
              (VOID)MmioRead32 (CciBase + 0x0118UL);
              CciScan[addr >> 5] |= (1U << (addr & 31U));
            }
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
            MmioWrite32 (CciBase + 0x0004UL, 0x000003F1UL);
            for (CTo = 0; CTo < 1000 && (MmioRead32 (CciBase + 0x0C0CUL) & 0x01000000UL) == 0; CTo++) { MicroSecondDelay (10); }
            MmioWrite32 (CciBase + 0x0C08UL, 0xFFFFFFFFUL);
            MmioWrite32 (CciBase + 0x0C00UL, 1U);
          }
          if (BbS5k == 0x30D2U) CamStat |= BIT12;
          if ((CciRaw[0] >> 8) == 0x0000D230U || ((CciRaw[0] >> 8) & 0xFFFFU) == 0x30D2U) CamStat |= BIT13;

          mCamDiagLen = AsciiSPrint (
            mCamDiagStr, sizeof (mCamDiagStr),
            "CAMSTAT=%08x RPMFAIL=%x\r\n"
            "PMIC: L17=%08x LVS3=%04x L23=%08x L12=%04x S3=%04x LVS1=%04x\r\n"
            "HW  : TOP=%08x CSID0=%08x CCI=%08x RSTIRQ=%08x\r\n"
            "ISP : VER=%08x RST0=%08x RST1=%08x VFE0=%08x\r\n"
            "CLK : MCLK0=%08x/%08x CCI=%08x/%08x\r\n"
            "GPIO: G19_IN=%x G20_IN=%x G57_IO=%x G90_IO=%x G19_CFG=%04x G20_CFG=%04x\r\n"
            "BB  : S5K(2D)=%04x(ack=%x) EEP(50)=%04x(ack=%x) SCAN=%08x %08x %08x %08x\r\n"
            "CCI : 2D=%08x(L%x,I%08x) 10=%08x(L%x,I%08x)\r\n"
            "CCI2: 50=%08x(L%x,I%08x) 0C=%08x(L%x,I%08x)\r\n"
            "CSCN: %08x %08x %08x %08x\r\n",
            CamStat, mCamRpmFail,
            PmL17, PmLvs3, PmL23, PmL12, PmS3, PmLvs1,
            TopVer, CsidVer, CciVer, RstIrq,
            IspifVer, IspifRst0, IspifRst1, Vfe0Ver,
            MclkRcgr, MclkCbcr, CciCbcr, CciAhb,
            G19InNp, G20InNp, G57Io, G90Io, G19Cfg, G20Cfg,
            BbS5k, BbS5kAck, BbEep, BbEepAck, BbScan[0], BbScan[1], BbScan[2], BbScan[3],
            CciRaw[0], CciLvl[0], CciIrq[0], CciRaw[1], CciLvl[1], CciIrq[1],
            CciRaw[2], CciLvl[2], CciIrq[2], CciRaw[3], CciLvl[3], CciIrq[3],
            CciScan[0], CciScan[1], CciScan[2], CciScan[3]
          );

          /* Persistent IMEM summary (0x5630 & 0x5634 survive BOTH warm reboot and GPU init!) */
          MmioWrite32 (0xFE805630UL, CamStat);
          MmioWrite32 (0xFE805634UL, (((CciRaw[0] >> 8) & 0xFFFFU) << 16) | (BbS5k & 0xFFFFU));
          MemoryFence ();
        }
      }
#endif

      GdscCx = MmioRead32 (MmBase + 0x4034);
      GdscGx = MmioRead32 (MmBase + 0x4024);
      CbcrGx = MmioRead32 (MmBase + 0x4028);
      RbbmId = ((GdscGx & BIT31) != 0 && (CbcrGx & BIT31) == 0) ? MmioRead32 (0xFDB00000) : 0xDEAD0000;
      (VOID)Ocm0;
      (VOID)ScmRc;
      (VOID)MdpRc;
      (VOID)MdpRet;
      (VOID)LockRc;
      (VOID)OcmVers;
      (VOID)Pscgc0;
      (VOID)Pscgc1;
      (VOID)PscgcSt;
      mGpuDiag[0]  = 0xCAFE0015;
      mGpuDiag[1]  = (UINT32)MdpRc;
      mGpuDiag[2]  = MdpRet;
      mGpuDiag[3]  = MmioRead32 (0xFD92A04CUL);    // MMU0 BFB 0x204c
      mGpuDiag[4]  = MmioRead32 (0xFD930000UL);    // MMU0 CB0 SCTLR
      mGpuDiag[5]  = MmioRead32 (0xFDB10000UL);    // MMU3 SMMU_sCR0
      mGpuDiag[6]  = MmioRead32 (0xFDB10020UL);    // MMU3 SMMU_IDR0
      mGpuDiag[7]  = MmioRead32 (0xFD930058UL);    // MMU0 CB0 FSR
      mGpuDiag[8]  = RbbmId;
      mGpuDiag[9]  = Pscgc0;
      mGpuDiag[10] = PscgcSt;
      mGpuDiag[11] = GdscGx;

#ifndef PHASE_C2_DAILY
      /* Phase C1 (Wi-Fi WCN3680): Configure TLMM GPIOs 36..40 (WCNSS 5-wire active: FUNC_1 | 6mA | PULL_DOWN = 0x85)
       * and probe TZ PAS_IS_SUPPORTED(PAS_WCNSS=6) + GCC_WCNSS_RESTART (0xFC401700). */
      {
        UINT32 g;
        UINT32 PasId  = 6; /* PAS_WCNSS = 6 */
        UINT32 PasRet = 0xEEEEEEEE;
        MmioWrite32 (0xFE805600UL, 0xC1000007UL); MemoryFence ();
        for (g = 36; g <= 40; g++) {
          MmioWrite32 (0xFD511000UL + g * 0x10UL, (2U << 6) | (1U << 2) | 1U);
        }
        MemoryFence ();
        MmioWrite32 (0xFE805600UL, 0xC1000008UL); MemoryFence ();
        /* PAS_IS_SUPPORTED_CMD = 7 (NOT 6 which is PAS_SHUTDOWN_CMD!) per onyx scm-pas.c */
        mWcnDiag[5] = (UINT32)QcomScmCall (2, 7, &PasId, sizeof (PasId), &PasRet, sizeof (PasRet));
        mWcnDiag[6] = PasRet;
        MmioWrite32 (0xFE805618UL, mWcnDiag[5]); MmioWrite32 (0xFE80561CUL, mWcnDiag[6]);

        /* Phase C1: Enable Crypto Engine 1 (CE1) clocks required by OnePlus X tz.img
         * tzbsp_pil_auth_reset_ns (0x805 -> 0xfe86043c reads CE1 0xFD41A000 for SHA-256)!
         * Matches onyx clock-8974.c ("scm"): GPLL0 (600MHz) -> ce1_clk_src (div=12 -> 50MHz,
         * CFG_RCGR=0x117 safe at LOW corner) + APCS_CLOCK_BRANCH_ENA_VOTE BIT3|BIT4|BIT5
         * (gcc_ce1_ahb_clk, gcc_ce1_axi_clk, gcc_ce1_clk). Never touch 0xFC401700 (XPU-locked)! */
        MmioOr32 (0xFC400000UL + 0x1480UL, BIT0); /* APCS_GPLL_ENA_VOTE: GPLL0 */
        for (Timeout = 0; Timeout < 1000; Timeout++) {
          if ((MmioRead32 (0xFC400000UL + 0x001CUL) & BIT17) != 0) {
            break;
          }
          MicroSecondDelay (10);
        }
        MmioWrite32 (0xFC400000UL + 0x1054UL, 0x00000117UL); /* CE1_CFG_RCGR: gpll0 / 12 = 50 MHz */
        MmioOr32    (0xFC400000UL + 0x1050UL, BIT0);         /* CE1_CMD_RCGR: UPDATE */
        for (Timeout = 0; Timeout < 1000; Timeout++) {
          if ((MmioRead32 (0xFC400000UL + 0x1050UL) & BIT0) == 0) {
            break;
          }
          MicroSecondDelay (10);
        }
        MmioOr32 (0xFC400000UL + 0x1484UL, BIT3 | BIT4 | BIT5); /* gcc_ce1_ahb + axi + core */
        for (Timeout = 0; Timeout < 1000; Timeout++) {
          if (((MmioRead32 (0xFC400000UL + 0x1044UL) |
                MmioRead32 (0xFC400000UL + 0x1048UL) |
                MmioRead32 (0xFC400000UL + 0x104CUL)) & BIT31) == 0) {
            break;
          }
          MicroSecondDelay (10);
        }
        mWcnDiag[7] = MmioRead32 (0xFC400000UL + 0x1044UL); /* CE1_CBCR (expect BIT31 == 0!) */
        MmioWrite32 (0xFE805620UL, mWcnDiag[7]);
        MmioWrite32 (0xFE805600UL, 0xC100000AUL); MemoryFence ();
      }
#ifdef A1_AUDIO
      /* A1 audio: let TZ boot the ADSP (PAS_Q6 = 1) later from Windows (qcpil v5).
       * - APCS_CLOCK_BRANCH_ENA_VOTE BIT26: LPASS may use GPLL0 (clock-8974.c reg_init, v2/pro)
       * - GCC_LPASS_Q6_AXI_CBCR (0xFC4011C0): the only branch HLOS enables before PAS_AUTH_AND_RESET
       * IMEM (only slots that survive a warm reset): 5660 = A1cxaapp (cx: 00 = CX vote OK, aa: 00 = AXI
       * branch running, pp: PAS_IS_SUPPORTED(1)), 5650 = PAS_AUTH_AND_RESET(1) result from qcpil v5 */
      {
        UINT32 A1Id  = 1;
        UINT32 A1Ret = 0xEEEEEEEE;
        MmioWrite32 (0xFE805650UL, 0x00000000UL);
        MmioWrite32 (0xFE805634UL, 0x00000000UL); /* qcsubsys v5: AD5Exxxx = ADSP failure reason */
        MmioOr32 (0xFC400000UL + 0x1484UL, BIT26);
        MmioOr32 (0xFC400000UL + 0x11C0UL, BIT0);
        for (Timeout = 0; Timeout < 1000; Timeout++) {
          if ((MmioRead32 (0xFC400000UL + 0x11C0UL) & BIT31) == 0) {
            break;
          }
          MicroSecondDelay (10);
        }
        (VOID)QcomScmCall (2, 7, &A1Id, sizeof (A1Id), &A1Ret, sizeof (A1Ret));
        MmioWrite32 (0xFE805660UL, 0xA1000000UL | ((mA1Cx != 0) ? 0x00EE0000UL : 0UL) |
                     (((MmioRead32 (0xFC400000UL + 0x11C0UL) & BIT31) != 0) ? 0x0000EE00UL : 0UL) | (A1Ret & 0xFFUL));
        MemoryFence ();
#ifdef A4_CODEC
        /* Rails are up: release the codec reset (Linux: low 20ms, high 20ms) and report what the PMIC really does.
         * 563C = C4 ff ee dd (ff: RPM NAK bits S2/S3/L1/DIV, ee: DIV_CLK1 EN_CTL, dd: divider)
         * 5640 = STATUS1 of S2, S3, L1 (BIT7 = VREG_OK) + GPIO15 EN_CTL
         * 564C = EN_CTL of S2, S3, L1 + GPIO15 MODE_CTL; 5654 = TLMM70/71 CFG found at entry */
        MicroSecondDelay (20000);
        MmioWrite32 (0xFD511004 + 63 * 0x10, BIT1);
        MicroSecondDelay (20000);
        if (mPm8x41 != NULL) {
#define A4RD(x)  ((UINT32)mPm8x41->pm8x41_reg_read (x) & 0xFFUL)
          MmioWrite32 (0xFE80563CUL, 0xC4000000UL | ((mA4Fail & 0xFFUL) << 16) | (A4RD (0x5B46) << 8) | A4RD (0x5B43));
          MmioWrite32 (0xFE805640UL, (A4RD (0x11708) << 24) | (A4RD (0x11A08) << 16) | (A4RD (0x14008) << 8) | A4RD (0xCE46));
          MmioWrite32 (0xFE80564CUL, (A4RD (0x11746) << 24) | (A4RD (0x11A46) << 16) | (A4RD (0x14046) << 8) | A4RD (0xCE40));
#undef A4RD
        }
#ifdef S1_SPK
        S1SpeakerInit ();                               /* S3 1.8V (TFA9890 VDDD) is up by now */
        MmioWrite32 (0xFE805654UL, mS1Diag);
#else
        MmioWrite32 (0xFE805654UL, mA4Tlmm7x);
#endif
        MemoryFence ();
#endif
      }
#endif
#endif
    }
  }
}

STATIC
UINT32
ReadL2Cpmr (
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
EFIAPI
OnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE                       *Handles = NULL;
  UINTN                            Count = 0;
  UINTN                            Idx;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root;
  EFI_FILE_PROTOCOL                *File;
  CHAR8                            Buf[1280];
  UINTN                            Len;
  UINT32                           CpuL[5];
  UINT32                           CpuM[4];
  UINT32                           CpuC[5];
  UINT32                           SysD[10];

  DEBUG ((DEBUG_ERROR, "[OnePlusX] STAGE: ReadyToBoot\n"));
#ifndef PHASE_C2_DAILY
  MmioWrite32 (0xFE805600UL, 0xC100000BUL); MemoryFence ();
#endif

  CpuL[0] = MmioRead32 (0xF908A004UL) & 0xFFU;
  CpuL[1] = MmioRead32 (0xF909A004UL) & 0xFFU;
  CpuL[2] = MmioRead32 (0xF90AA004UL) & 0xFFU;
  CpuL[3] = MmioRead32 (0xF90BA004UL) & 0xFFU;
  CpuL[4] = MmioRead32 (0xF9016004UL) & 0xFFU;
  CpuM[0] = MmioRead32 (0xF908A000UL) & 0x7U;
  CpuM[1] = MmioRead32 (0xF909A000UL) & 0x7U;
  CpuM[2] = MmioRead32 (0xF90AA000UL) & 0x7U;
  CpuM[3] = MmioRead32 (0xF90BA000UL) & 0x7U;
  CpuC[0] = ReadL2Cpmr (0x4501U) & 0xFFFFU;
  CpuC[1] = ReadL2Cpmr (0x5501U) & 0xFFFFU;
  CpuC[2] = ReadL2Cpmr (0x6501U) & 0xFFFFU;
  CpuC[3] = ReadL2Cpmr (0x7501U) & 0xFFFFU;
  CpuC[4] = ReadL2Cpmr (0x0500U) & 0xFFFFU;
  SysD[0] = MmioRead32 (0xF9012014UL); // L2_SAW_PMIC_STS (VDD_APC = lo8 * 5 mV)
  SysD[1] = MmioRead32 (0xF9012020UL); // L2_SAW_AVS_CTL
  SysD[2] = MmioRead32 (0xF9012030UL); // L2_SAW_SPM_CTL
  SysD[3] = MmioRead32 (0xFC4B80B0UL); // QFPROM Speed/PVS bin
  SysD[4] = MmioRead32 (0xFC4B80B4UL); // QFPROM PVS blow status
  SysD[5] = MmioRead32 (0xFC4004D4UL); // GCC_SDCC1_APPS_CFG_RCGR
  SysD[6] = MmioRead32 (0xF9824928UL); // SDCC1 HOST_CTRL1/PWR
  SysD[7] = MmioRead32 (0xF982492CUL); // SDCC1 CLK_CTRL/TMO
  SysD[8] = MmioRead32 (0xF982493CUL); // SDCC1 ACMD_ERR/HOST_CTRL2
  SysD[9] = MmioRead32 (0xF9824940UL); // SDCC1 CAPS0

  Len = AsciiSPrint (
          Buf, sizeof (Buf),
          "MAGIC=%08x WCN: L6=%08x L11=%08x L12=%08x L19=%08x CXO=%08x PASRC=%08x PASOK=%08x RST=%08x\r\n"
          "CPU  : L0=%02x/%x/%04x L1=%02x/%x/%04x L2=%02x/%x/%04x L3=%02x/%x/%04x LL2=%02x/%04x RPM=%08x/%08x/%08x/%08x/%08x\r\n"
          "SYS  : SAW=%08x AVS=%08x SPM=%08x EF0=%08x EF1=%08x SDRCG=%08x SD1=%08x SDCLK=%08x SD2=%08x SDCAP=%08x\r\n"
          "UEFI4: ISEL=%08x DSPP=%08x SXY=%08x OXY=%08x UNP=%08x DMAC=%08x DMAB=%08x DMAL=%08x LCTL=%08x LSWP=%08x\r\n"
          "UPHY4: EOT=%08x PT0=%08x PT1=%08x PR0=%08x TT1=%08x CB1=%08x LSTA=%08x PC0=%08x\r\n"
          "WIN4 : ISEL=%08x DSPP=%08x SXY=%08x OXY=%08x UNP=%08x CCOL=%08x DMAC=%08x DMAB=%08x DMAL=%08x LCTL=%08x LSWP=%08x EOT=%08x\r\n"
          "WPHY4: PT0=%08x PT1=%08x PR0=%08x TT1=%08x CB1=%08x PIX0=%08x PNZ=%08x MAIR=%08x L1=%08x L2=%08x PIXOR=%08x\r\n",
#ifdef PHASE_C2_DAILY
          0xCAFE00C2,
#else
          0xCAFE00C1,
#endif
          mWcnDiag[0], mWcnDiag[1], mWcnDiag[2], mWcnDiag[3], mWcnDiag[4], mWcnDiag[5], mWcnDiag[6], mWcnDiag[7],
          CpuL[0], CpuM[0], CpuC[0], CpuL[1], CpuM[1], CpuC[1], CpuL[2], CpuM[2], CpuC[2], CpuL[3], CpuM[3], CpuC[3], CpuL[4], CpuC[4],
          mRpmDiag[0], mRpmDiag[1], mRpmDiag[2], mRpmDiag[3], mRpmDiag[4],
          SysD[0], SysD[1], SysD[2], SysD[3], SysD[4], SysD[5], SysD[6], SysD[7], SysD[8], SysD[9],
          mUefiDisp[0], mUefiDisp[1], mUefiDisp[2], mUefiDisp[3], mUefiDisp[4], mUefiDisp[5], mUefiDisp[6], mUefiDisp[7], mUefiDisp[8], mUefiDisp[9],
          mUefiDisp[10], mUefiDisp[11], mUefiDisp[12], mUefiDisp[13], mUefiDisp[14], mUefiDisp[15], mUefiDisp[16], mUefiDisp[17],
          mWinSnap[0], mWinSnap[1], mWinSnap[2], mWinSnap[3], mWinSnap[4], mWinSnap[5], mWinSnap[6], mWinSnap[7], mWinSnap[8], mWinSnap[9], mWinSnap[10], mWinSnap[11],
          mWinSnap[12], mWinSnap[13], mWinSnap[14], mWinSnap[15], mWinSnap[16], mWinSnap[17], mWinSnap[18], mWinSnap[19], mWinSnap[20], mWinSnap[21], mWinSnap[22]
          );

  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &Count, &Handles))) {
    for (Idx = 0; Idx < Count; Idx++) {
      EFI_PARTITION_INFO_PROTOCOL  *PartInfo = NULL;
      /* Only write to the GPT partition named "EFIESP" (p27). Never touch modem/other FAT volumes. */
      if (EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiPartitionInfoProtocolGuid, (VOID **)&PartInfo)) ||
          PartInfo == NULL || PartInfo->Type != PARTITION_TYPE_GPT ||
          StrCmp (PartInfo->Info.Gpt.PartitionName, L"EFIESP") != 0) {
        continue;
      }
      if (!EFI_ERROR (gBS->HandleProtocol (Handles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs))) {
        if (!EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
          if (!EFI_ERROR (Root->Open (Root, &File, L"gpu_diag.txt", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
            UINTN Wr = Len;
            File->Write (File, &Wr, Buf);
            File->Flush (File);
            File->Close (File);
#ifdef CAM1_REAR
            if (mCamDiagLen > 0 && !EFI_ERROR (Root->Open (Root, &File, L"cam_diag.txt", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0))) {
              UINTN CWr = mCamDiagLen;
              File->Write (File, &CWr, mCamDiagStr);
              File->Flush (File);
              File->Close (File);
            }
#endif
            Root->Close (Root);
            break;
          }
          Root->Close (Root);
        }
      }
    }
    FreePool (Handles);
  }
#ifdef ENABLE_PMIC_WD
  /* Optional PM8941 PON PMIC_WD = 75s warm-reset (ONLY when -D ENABLE_PMIC_WD=TRUE;
   * disabled by default now that C1 Wi-Fi boots cleanly past PIL_START into Windows!) */
  if (mPm8x41 != NULL && mPm8x41->pm8x41_reg_write != NULL && mPm8x41->pm8x41_reg_read != NULL) {
    UINT32 PreWd = ((UINT32)mPm8x41->pm8x41_reg_read (0x854)) |
                   ((UINT32)mPm8x41->pm8x41_reg_read (0x855) << 8) |
                   ((UINT32)mPm8x41->pm8x41_reg_read (0x856) << 16) |
                   ((UINT32)mPm8x41->pm8x41_reg_read (0x857) << 24);
    MmioWrite32 (0xFE805624UL, PreWd);
    mPm8x41->pm8x41_reg_write (0x857, 0x00); /* Disable WD before reconfiguring */
    MicroSecondDelay (300);
    mPm8x41->pm8x41_reg_write (0x854, 75);   /* S1 timer = 75s (0..127s) */
    mPm8x41->pm8x41_reg_write (0x855, 0x03); /* S2 timer = 100ms */
    mPm8x41->pm8x41_reg_write (0x856, 0x01); /* S2 reset type = WARM RESET (preserves IMEM cookie) */
    mPm8x41->pm8x41_reg_write (0x857, 0x80); /* Enable PMIC_WD */
    mPm8x41->pm8x41_reg_write (0x858, 0x01); /* Pet countdown */
    MemoryFence ();
  }
#else
  if (mPm8x41 != NULL && mPm8x41->pm8x41_reg_write != NULL) {
    mPm8x41->pm8x41_reg_write (0x857, 0x00); /* Ensure PMIC_WD is OFF so live Windows stays up */
    MemoryFence ();
  }
#endif
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
#ifdef AUTO_TWRP_COOKIE
  /* Pre-arm IMEM restart_reason = RECOVERY_MODE (TWRP) so both BSOD & warm hard-resets land in TWRP */
  MmioWrite32 (0xFE805600UL, 0xC100000DUL);
  MmioWrite32 (0xFE80565CUL, 0x77665502UL);
  MemoryFence ();
#endif
}

STATIC
VOID
EFIAPI
OnEndOfDxe (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS  St;
  UINTN       Sz = 0;
  UINT8       ValOne  = 1;
  UINT8       ValZero = 0;

  /* Publish UEFI db (MS Testing Root CA 2010 + MS WinProd PCA 2011) so SecureBoot=1 allows TestSigning */
  mDbSetSt = (UINT32)gRT->SetVariable (
                            L"db",
                            &mEfiImgSecDbGuid,
                            EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                            sizeof (mUefiDb),
                            (VOID *)mUefiDb
                            );

  /* Publish SecureBoot=1 and SetupMode=0 so bootarm.efi loads CurrentPolicy (SbcpFlightPolicy.p7b) */
  mSbSetSt = (UINT32)gRT->SetVariable (
                            L"SecureBoot",
                            &gEfiGlobalVariableGuid,
                            EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                            sizeof (ValOne),
                            &ValOne
                            );
  mSmSetSt = (UINT32)gRT->SetVariable (
                            L"SetupMode",
                            &gEfiGlobalVariableGuid,
                            EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                            sizeof (ValZero),
                            &ValZero
                            );

  /* Publish official Microsoft-signed SbcpFlightPolicy.p7b as UEFI CurrentPolicy variable */
  St = gRT->SetVariable (
              L"CurrentPolicy",
              &mMsSbcpGuid,
              EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
              sizeof (mSbcpFlightPolicy),
              (VOID *)mSbcpFlightPolicy
              );
  mSbcpSetSt = (UINT32)St;

  gRT->GetVariable (L"CurrentPolicy", &mMsSbcpGuid, NULL, &Sz, NULL);
  mSbcpGetSz = (UINT32)Sz;
  DEBUG ((DEBUG_ERROR, "[OnePlusX] SB=%x SM=%x CurrentPolicy=%r Size=%u\n", mSbSetSt, mSmSetSt, St, (UINT32)Sz));
}

EFI_STATUS
EFIAPI
MSM8974PkgEntryPoint (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_SYSTEM_TABLE   *SystemTable
  )
{
  EFI_STATUS            Status;
  EFI_EVENT             EndOfDxeEvent;
  EFI_EVENT             ReadyToBootEvent;
  EFI_EVENT             ExitBsEvent;

  Status = gBS->LocateProtocol (&gEfiCpuArchProtocolGuid, NULL, (VOID **)&gCpu);
  ASSERT_EFI_ERROR(Status);

  InitPeripherals ();

  /* Omit OnEndOfDxe (SecureBoot=1/CurrentPolicy) to preserve exact ptbl_te testsigning behavior! */
  (VOID)EndOfDxeEvent;
  (VOID)OnEndOfDxe;

  gBS->CreateEventEx (
         EVT_NOTIFY_SIGNAL,
         TPL_CALLBACK,
         OnReadyToBoot,
         NULL,
         &gEfiEventReadyToBootGuid,
         &ReadyToBootEvent
         );

  gBS->CreateEventEx (
         EVT_NOTIFY_SIGNAL,
         TPL_NOTIFY,
         OnExitBootServices,
         NULL,
         &gEfiEventExitBootServicesGuid,
         &ExitBsEvent
         );

  return Status;
}
