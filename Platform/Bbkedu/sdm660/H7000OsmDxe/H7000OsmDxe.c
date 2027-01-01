/** @file
  H7000 OSM CPU frequency driver.

  Reads the SDM660 OSM hardware (cluster 0 little, cluster 1 big), dumps
  its LUT and state to h7000_osm_dump.log on every FAT volume and, only if
  the OSM is already enabled and the LUT contains the requested maximum
  frequencies (1843.2 MHz / 2457.6 MHz), requests those LUT indexes through
  DCVS_PERF_STATE_DESIRED_REG.

  The OSM MMIO window 0x179C0000..0x179C3FFF is added to the PrePi memory
  map in PlatformMemoryMapLib.c; it is not mapped by the stock UEFI map.
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Protocol/EFIClock.h>
#include <Protocol/SimpleFileSystem.h>

#define LOG_CAPACITY        8192
#define OSM_PHYS_BASE       0x179C0000ULL
#define OSM_CLUSTER_STRIDE  0x2000ULL
#define OSM_LUT_ENTRY_SIZE  0x20U
#define OSM_LUT_DUMP_COUNT  10U

#define OSM_VERSION_REG     0x0000U
#define OSM_ENABLE_REG      0x1004U
#define OSM_INDEX_REG       0x1150U
#define OSM_FREQ_REG        0x1154U
#define OSM_VOLT_REG        0x1158U
#define OSM_OVERRIDE_REG    0x115CU
#define OSM_SPARE_REG       0x1164U
#define OSM_DESIRED_REG     0x1F10U

#define LITTLE_TARGET_L     0x60U   /* 1843.2 MHz / 19.2 MHz */
#define BIG_TARGET_L        0x80U   /* 2457.6 MHz / 19.2 MHz */

STATIC CHAR8  mLog[LOG_CAPACITY];
STATIC UINTN  mLogLen;

STATIC
VOID
LogAppend (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Args;

  if (mLogLen >= LOG_CAPACITY - 1) {
    return;
  }

  VA_START (Args, Format);
  AsciiVSPrint (mLog + mLogLen, LOG_CAPACITY - mLogLen, Format, Args);
  VA_END (Args);
  mLogLen = AsciiStrLen (mLog);
}

STATIC
VOID
WriteLogVolume (
  IN EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  UINTN              Size;

  if (mLogLen == 0) {
    return;
  }

  Root = NULL;
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || (Root == NULL)) {
    return;
  }

  File = NULL;
  Status = Root->Open (
                   Root,
                   &File,
                   L"h7000_osm_dump.log",
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE,
                   0
                   );
  if (!EFI_ERROR (Status) && (File != NULL)) {
    File->Delete (File);
    File = NULL;
  }

  File = NULL;
  Status = Root->Open (
                   Root,
                   &File,
                   L"h7000_osm_dump.log",
                   EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                   0
                   );
  if (!EFI_ERROR (Status) && (File != NULL)) {
    Size = mLogLen;
    File->Write (File, &Size, mLog);
    File->Flush (File);
    File->Close (File);
  }

  Root->Close (Root);
}

STATIC
VOID
WriteLogAllVolumes (
  VOID
  )
{
  EFI_STATUS                           Status;
  EFI_HANDLE                           *Handles;
  UINTN                                Count;
  UINTN                                Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL      *Fs;

  Handles = NULL;
  Count   = 0;
  Status  = gBS->LocateHandleBuffer (
                   ByProtocol,
                   &gEfiSimpleFileSystemProtocolGuid,
                   NULL,
                   &Count,
                   &Handles
                   );
  if (EFI_ERROR (Status) || (Handles == NULL)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    Fs = NULL;
    Status = gBS->HandleProtocol (
                    Handles[Index],
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&Fs
                    );
    if (!EFI_ERROR (Status) && (Fs != NULL)) {
      WriteLogVolume (Fs);
    }
  }

  FreePool (Handles);
}

STATIC
VOID
DumpCluster (
  IN UINT32  Cluster
  )
{
  UINTN   Base;
  UINTN   PllBase;
  UINTN   RcgAddr;
  UINT32  Enable;
  UINT32  Desired;
  UINT32  Version;
  UINT32  PllMode;
  UINT32  PllL;
  UINT32  PllUser;
  UINT32  PllStatus;
  UINT32  RcgCfg;
  UINT32  RcgCmd;
  UINT32  TargetL;
  UINT32  TargetLFoundIndex;
  BOOLEAN TargetLFound;
  UINT32  BestL;
  UINT32  BestIndex;
  UINT32  IndexReg;
  UINT32  FreqReg;
  UINT32  VoltReg;
  UINT32  OverrideReg;
  UINT32  SpareReg;
  UINT32  LVal;
  UINT32  Loop;

  if (Cluster == 0) {
    Base   = (UINTN)(OSM_PHYS_BASE);
    PllBase = 0x17916000U;
    RcgAddr = 0x17911054U;
    TargetL = LITTLE_TARGET_L;
  } else {
    Base   = (UINTN)(OSM_PHYS_BASE + OSM_CLUSTER_STRIDE);
    PllBase = 0x17816000U;
    RcgAddr = 0x17811054U;
    TargetL = BIG_TARGET_L;
  }

  Version  = MmioRead32 (Base + OSM_VERSION_REG);
  Enable   = MmioRead32 (Base + OSM_ENABLE_REG);
  Desired  = MmioRead32 (Base + OSM_DESIRED_REG);
  PllMode  = MmioRead32 (PllBase + 0x0);
  PllL     = MmioRead32 (PllBase + 0x4);
  PllUser  = MmioRead32 (PllBase + 0xC);
  PllStatus = MmioRead32 (PllBase + 0x2C);
  RcgCfg   = MmioRead32 (RcgAddr);
  RcgCmd   = MmioRead32 (RcgAddr - 4);

  LogAppend (
    "Cluster %u base=0x%x version=0x%08x enable=0x%08x desired=0x%08x\n",
    Cluster,
    (UINT32)Base,
    Version,
    Enable,
    Desired
    );
  LogAppend (
    "  PLL mode=0x%08x l_val=0x%08x user=0x%08x status=0x%08x RCG cfg=0x%08x cmd=0x%08x\n",
    PllMode,
    PllL,
    PllUser,
    PllStatus,
    RcgCfg,
    RcgCmd
    );

  TargetLFound      = FALSE;
  TargetLFoundIndex = 0;
  BestL             = 0;
  BestIndex         = 0;

  for (Loop = 0; Loop < OSM_LUT_DUMP_COUNT; Loop++) {
    UINTN Entry;

    Entry = Base + OSM_INDEX_REG + Loop * OSM_LUT_ENTRY_SIZE;
    IndexReg    = MmioRead32 (Entry + (OSM_INDEX_REG - OSM_INDEX_REG));
    FreqReg     = MmioRead32 (Entry + (OSM_FREQ_REG - OSM_INDEX_REG));
    VoltReg     = MmioRead32 (Entry + (OSM_VOLT_REG - OSM_INDEX_REG));
    OverrideReg = MmioRead32 (Entry + (OSM_OVERRIDE_REG - OSM_INDEX_REG));
    SpareReg    = MmioRead32 (Entry + (OSM_SPARE_REG - OSM_INDEX_REG));
    LVal        = FreqReg & 0xFFU;

    LogAppend (
      "  LUT[%u] index=0x%08x freq=0x%08x l=0x%02x volt=0x%08x over=0x%08x spare=0x%08x\n",
      Loop,
      IndexReg,
      FreqReg,
      LVal,
      VoltReg,
      OverrideReg,
      SpareReg
      );

    if ((FreqReg != 0) && (VoltReg != 0) && (OverrideReg != 0)) {
      if (!TargetLFound && (LVal == TargetL) && ((FreqReg & 0xFFFFFF00U) == 0x04040000U)) {
        TargetLFound      = TRUE;
        TargetLFoundIndex = Loop;
      }

      if (LVal > BestL) {
        BestL     = LVal;
        BestIndex = Loop;
      }
    }
  }

  LogAppend (
    "  target_l=0x%02x found=%u index=%u best_l=0x%02x best_index=%u\n",
    TargetL,
    TargetLFound,
    TargetLFoundIndex,
    BestL,
    BestIndex
    );

  if ((Enable & 0x1U) && TargetLFound) {
    LogAppend (
      "  writing DCVS_PERF_STATE_DESIRED index=%u ...\n",
      TargetLFoundIndex
      );
    WriteLogAllVolumes ();

    MmioWrite32 (Base + OSM_DESIRED_REG, TargetLFoundIndex);
    MemoryFence ();
    gBS->Stall (10000);

    Desired = MmioRead32 (Base + OSM_DESIRED_REG);
    PllL    = MmioRead32 (PllBase + 0x4);
    PllMode = MmioRead32 (PllBase + 0x0);
    LogAppend (
      "  after write desired=0x%08x pll_l=0x%08x pll_mode=0x%08x\n",
      Desired,
      PllL,
      PllMode
      );
    WriteLogAllVolumes ();
  } else {
    LogAppend (
      "  no write: enable_bit=%u target_found=%u\n",
      Enable & 0x1U,
      TargetLFound
      );
    WriteLogAllVolumes ();
  }
}

EFI_STATUS
EFIAPI
H7000OsmEntryPoint (
  IN EFI_HANDLE         ImageHandle,
  IN EFI_SYSTEM_TABLE   *SystemTable
  )
{
  EFI_STATUS            Status;
  EFI_CLOCK_PROTOCOL    *Clock;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  mLogLen = 0;
  ZeroMem (mLog, sizeof (mLog));

  LogAppend ("H7000OsmDxe: start, OSM MMIO 0x179c0000..0x179c3fff\n");
  WriteLogAllVolumes ();

  Clock = NULL;
  Status = gBS->LocateProtocol (&gEfiClockProtocolGuid, NULL, (VOID **)&Clock);
  LogAppend (
    "EFIClock locate status=0x%08x%a\n",
    (UINT32)Status,
    (Clock != NULL) ? " present" : ""
    );
  if (!EFI_ERROR (Status) && (Clock != NULL)) {
    LogAppend ("EFIClock version=0x%x\n", (UINT32)Clock->Version);
  }

  LogAppend ("Reading OSM registers...\n");
  WriteLogAllVolumes ();

  DumpCluster (0);
  DumpCluster (1);

  LogAppend ("H7000OsmDxe: done\n");
  WriteLogAllVolumes ();
  Print (L"%a", mLog);

  return EFI_SUCCESS;
}
