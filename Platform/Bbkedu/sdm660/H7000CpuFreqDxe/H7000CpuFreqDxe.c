/** @file
  H7000 fixed CPU frequency driver.

  Sets the two SDM660 APCS CPU cluster clocks to fixed frequencies through
  the Qualcomm EFIClock protocol:
    apcs_cluster0_clk (little) -> 1843.2 MHz
    apcs_cluster1_clk (big)    -> 2457.6 MHz

  Results are written to h7000_cpufreq.log on every FAT volume (normally the
  ESP) so they can be read without a serial console.
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/UefiLib.h>
#include <Protocol/EFIClock.h>
#include <Protocol/SimpleFileSystem.h>

#define LOG_CAPACITY       4096
#define LITTLE_TARGET_HZ   1843200000U
#define BIG_TARGET_HZ      2457600000U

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

  /* Remove an old log so the new one is not mixed with stale content. */
  File = NULL;
  Status = Root->Open (
                   Root,
                   &File,
                   L"h7000_cpufreq.log",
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
                   L"h7000_cpufreq.log",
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
TryCluster (
  IN EFI_CLOCK_PROTOCOL  *Clock,
  IN CONST CHAR8         *Name,
  IN UINT32              TargetHz
  )
{
  EFI_STATUS  Status;
  UINTN       Id;
  UINT32      Freq;
  UINT32      Result;

  Id      = 0;
  Freq    = 0;
  Result  = 0;

  Status = Clock->GetClockID (Clock, Name, &Id);
  LogAppend (
    "%a: GetClockID status=0x%08x id=0x%x\n",
    Name,
    (UINT32)Status,
    (UINT32)Id
    );
  if (EFI_ERROR (Status)) {
    WriteLogAllVolumes ();
    return;
  }

  Status = Clock->GetClockFreqHz (Clock, Id, &Freq);
  LogAppend (
    "%a: before freq status=0x%08x freq=%u Hz\n",
    Name,
    (UINT32)Status,
    Freq
    );
  WriteLogAllVolumes ();

  if (TargetHz == 0) {
    return;
  }

  LogAppend (
    "%a: SetClockFreqHz target=%u Hz AT_MOST ...\n",
    Name,
    TargetHz
    );
  WriteLogAllVolumes ();

  Status = Clock->SetClockFreqHz (
                    Clock,
                    Id,
                    TargetHz,
                    EFI_CLOCK_FREQUENCY_HZ_AT_MOST,
                    &Result
                    );
  LogAppend (
    "%a: SetClockFreqHz status=0x%08x result=%u Hz\n",
    Name,
    (UINT32)Status,
    Result
    );

  gBS->Stall (1000);

  Freq = 0;
  Status = Clock->GetClockFreqHz (Clock, Id, &Freq);
  LogAppend (
    "%a: after freq status=0x%08x freq=%u Hz\n",
    Name,
    (UINT32)Status,
    Freq
    );
  WriteLogAllVolumes ();
}

STATIC
VOID
TryReadOnlyClock (
  IN EFI_CLOCK_PROTOCOL  *Clock,
  IN CONST CHAR8         *Name
  )
{
  EFI_STATUS  Status;
  UINTN       Id;
  UINT32      Freq;

  Id     = 0;
  Freq   = 0;
  Status = Clock->GetClockID (Clock, Name, &Id);
  LogAppend (
    "%a: GetClockID status=0x%08x id=0x%x\n",
    Name,
    (UINT32)Status,
    (UINT32)Id
    );
  if (EFI_ERROR (Status)) {
    return;
  }

  Status = Clock->GetClockFreqHz (Clock, Id, &Freq);
  LogAppend (
    "%a: freq status=0x%08x freq=%u Hz\n",
    Name,
    (UINT32)Status,
    Freq
    );
}

EFI_STATUS
EFIAPI
H7000CpuFreqEntryPoint (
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

  LogAppend ("H7000CpuFreq: fixed frequencies little=1843200000 Hz big=2457600000 Hz\n");

  Clock = NULL;
  Status = gBS->LocateProtocol (&gEfiClockProtocolGuid, NULL, (VOID **)&Clock);
  LogAppend ("H7000CpuFreq: EFIClock status=0x%08x\n", (UINT32)Status);
  if (EFI_ERROR (Status) || (Clock == NULL)) {
    WriteLogAllVolumes ();
    Print (L"%a", mLog);
    return EFI_SUCCESS;
  }

  LogAppend ("H7000CpuFreq: EFIClock version=0x%x\n", (UINT32)Clock->Version);

  TryReadOnlyClock (Clock, "apcs_cci_clk");
  TryCluster (Clock, "apcs_cluster0_clk", LITTLE_TARGET_HZ);
  TryCluster (Clock, "apcs_cluster1_clk", BIG_TARGET_HZ);
  TryCluster (Clock, "apcs_cluster0_clk", 0);
  TryCluster (Clock, "apcs_cluster1_clk", 0);

  LogAppend ("H7000CpuFreq: done\n");
  WriteLogAllVolumes ();
  Print (L"%a", mLog);

  return EFI_SUCCESS;
}
