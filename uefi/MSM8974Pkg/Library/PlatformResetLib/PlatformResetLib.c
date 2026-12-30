/** @file
  MSM8974 Platform ResetSystemLib using PS_HOLD (0xFC4AB000)
  Virtual-mode safe: marks PS_HOLD EFI_MEMORY_RUNTIME and converts pointer
  on EVT_SIGNAL_VIRTUAL_ADDRESS_CHANGE so Windows Restart/Shutdown reboots cleanly.
**/

#include <Uefi.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>
#include <Guid/EventGroup.h>

#define PS_HOLD_PHYS  0xFC4AB000UL
#define PS_HOLD_SIZE  SIZE_4KB

#ifdef AUTO_TWRP_COOKIE
#define IMEM_COOKIE_PHYS    0xFE805000UL
#define IMEM_COOKIE_SIZE    SIZE_4KB
#define IMEM_RESTART_OFF    0x65CUL
#define RECOVERY_MODE_MAGIC 0x77665502UL
STATIC UINTN      mImemBase = IMEM_COOKIE_PHYS;
#endif

STATIC UINTN      mPsHold = PS_HOLD_PHYS;
STATIC EFI_EVENT  mVaEvent = NULL;

STATIC
VOID
EFIAPI
PsHoldVaChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mPsHold);
#ifdef AUTO_TWRP_COOKIE
  EfiConvertPointer (0, (VOID **)&mImemBase);
#endif
}

EFI_STATUS
EFIAPI
PlatformResetLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_STATUS                       Status;

  Status = gDS->GetMemorySpaceDescriptor (PS_HOLD_PHYS, &Desc);
  if (EFI_ERROR (Status) || Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    PS_HOLD_PHYS,
                    PS_HOLD_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
    if (!EFI_ERROR (Status)) {
      Desc.Capabilities = EFI_MEMORY_UC | EFI_MEMORY_RUNTIME;
    }
  }

  gDS->SetMemorySpaceCapabilities (
         PS_HOLD_PHYS,
         PS_HOLD_SIZE,
         Desc.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
         );
  gDS->SetMemorySpaceAttributes (
         PS_HOLD_PHYS,
         PS_HOLD_SIZE,
         EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
         );

#ifdef AUTO_TWRP_COOKIE
  Status = gDS->GetMemorySpaceDescriptor (IMEM_COOKIE_PHYS, &Desc);
  if (EFI_ERROR (Status) || Desc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    IMEM_COOKIE_PHYS,
                    IMEM_COOKIE_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
    if (!EFI_ERROR (Status)) {
      Desc.Capabilities = EFI_MEMORY_UC | EFI_MEMORY_RUNTIME;
    }
  }
  gDS->SetMemorySpaceCapabilities (
         IMEM_COOKIE_PHYS,
         IMEM_COOKIE_SIZE,
         Desc.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
         );
  gDS->SetMemorySpaceAttributes (
         IMEM_COOKIE_PHYS,
         IMEM_COOKIE_SIZE,
         EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
         );
#endif

  return gBS->CreateEventEx (
                EVT_NOTIFY_SIGNAL,
                TPL_NOTIFY,
                PsHoldVaChange,
                NULL,
                &gEfiEventVirtualAddressChangeGuid,
                &mVaEvent
                );
}

STATIC
VOID
DoPsHoldReset (
  VOID
  )
{
#ifdef AUTO_TWRP_COOKIE
  MmioWrite32 (mImemBase + IMEM_RESTART_OFF, RECOVERY_MODE_MAGIC);
#endif
  ArmDataSynchronizationBarrier ();
  MmioWrite32 (mPsHold, 0);
  for (;;) {
    CpuPause ();
  }
}

VOID
EFIAPI
ResetCold (
  VOID
  )
{
  DoPsHoldReset ();
}

VOID
EFIAPI
ResetWarm (
  VOID
  )
{
  DoPsHoldReset ();
}

VOID
EFIAPI
ResetShutdown (
  VOID
  )
{
  DoPsHoldReset ();
}

VOID
EFIAPI
ResetPlatformSpecific (
  IN UINTN  DataSize,
  IN VOID   *ResetData
  )
{
  DoPsHoldReset ();
}

VOID
EFIAPI
ResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  DoPsHoldReset ();
}
