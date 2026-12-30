//
// MpParkDxe/ParkAsm.S — AP parking loop for OnePlus X (MSM8974, Krait, ARMv7).
// ARM Parking Protocol v1 (same mailbox layout as Qualcomm's own WP firmware
// on Mi 4 LTE / Lumia 930: MADT GICC n ParkedAddress = 0x00301000 + n*0x1000).
//
// This blob is copied at runtime to PARK_CODE_BASE (0x00300000, reserved
// "MPPark Code", EfiRuntimeServicesCode, uncached) and TZ cold-boots CPU1..3
// there (scm_set_boot_addr). It must be position independent and ARM (A32):
// TZ enters it in ARM state, non-secure SVC, MMU/caches off.
//
// Mailbox n (4 KiB):
//   +0x000 ProcessorId (u32)  written by the OS (= MADT AcpiProcessorUid = n)
//   +0x008 JumpAddress (u64)  written by the OS; AP clears it to acknowledge
//   +0x800 firmware area (ours): +0x800 alive marker 0xA11FE00n,
//          +0x804 CNTFRQ seen by this core, +0x808 MPIDR, +0x80C loop counter
//
    .text
    .syntax unified
    .arm
    .arch armv7-a
    .global ParkStart
    .global ParkEnd
    .p2align 5
ParkStart:
    cpsid   aif
    // Make sure we run with MMU / D-cache off and nothing stale is cached.
    mrc     p15, 0, r0, c1, c0, 0           // SCTLR (NS)
    bic     r0, r0, #0x5                    // M=0, C=0
    mcr     p15, 0, r0, c1, c0, 0
    mov     r0, #0
    mcr     p15, 0, r0, c7, c5, 0           // ICIALLU
    mcr     p15, 0, r0, c7, c5, 6           // BPIALL
    mcr     p15, 0, r0, c8, c7, 0           // TLBIALL
    dsb
    isb

    mrc     p15, 0, r4, c0, c0, 5           // MPIDR
    mov     r8, r4
    and     r4, r4, #3                      // Aff0 = core id (0..3 on 8974)
    movw    r5, #0x1000
    movt    r5, #0x0030                     // r5 = 0x00301000
    add     r5, r5, r4, lsl #12             // r5 = my mailbox

    movw    r6, #0xE000
    movt    r6, #0xA11F
    orr     r6, r6, r4
    str     r6, [r5, #0x800]                // alive marker for the BSP
    mrc     p15, 0, r6, c14, c0, 0          // CNTFRQ (0 => this core's timer is unusable)
    str     r6, [r5, #0x804]
    str     r8, [r5, #0x808]
    mov     r9, #0
    dsb

1:  ldr     r6, [r5, #0x000]                // ProcessorId
    cmp     r6, r4
    bne     2f
    ldr     r7, [r5, #0x008]                // JumpAddress (low 32 bits; ARM32 OS)
    cmp     r7, #0
    beq     2f
    mov     r6, #0
    str     r6, [r5, #0x008]                // acknowledge: JumpAddress = 0
    str     r6, [r5, #0x00C]
    dsb
    isb
    mov     r0, r5                          // r0 = mailbox address
    bx      r7                              // ARM or Thumb entry (bit 0)

2:  add     r9, r9, #1
    str     r9, [r5, #0x80C]                // heartbeat (diagnostics only)
    mov     r6, #0x400                      // short spin; no WFI, GIC untouched
3:  subs    r6, r6, #1
    bne     3b
    b       1b

    .p2align 2
ParkEnd:
