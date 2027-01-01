/** @file
  H7000 (BBK S5 / SDM660) pre-OS touch hardware init for Windows on ARM.

  This is NOT a UEFI touch driver: it installs no input protocol and does not
  touch SimpleInit.  It only prepares the FocalTech FT3518 controller for the
  Windows HID minidriver (ACPI\FTSC3518) that is loaded later by Windows PE:

    - enable gcc_blsp1_ahb_clk + gcc_blsp1_qup1_i2c_apps_clk (19.2 MHz)
    - mux TLMM GPIO2/3 to blsp_i2c1 (mux value 3)
    - GPIO66 reset (output), GPIO67 interrupt (input)
    - reset pulse: low 2 ms, high 200 ms
    - probe the UEFI I2C instances for FT3518 chip id (0x81/0x54 or 0x10/0x82);
      if the chip answers with a non-standard id (i.e. it is still in HID-I2C
      mode) send "EB AA 09" (hid2std) and re-read the id
    - leave the clocks enabled and the chip in standard I2C mode

  The Windows-side XMax/YMax are 1600 x 2176, I2C address 0x38 (BLSP1 QUP1).
**/
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Protocol/EFIClock.h>
#include <Protocol/EFITlmm.h>
#include <Protocol/EFII2C.h>

#define H7000_TOUCH_I2C_ADDR        0x38
#define H7000_TOUCH_RESET_GPIO      66
#define H7000_TOUCH_IRQ_GPIO        67
#define H7000_TOUCH_I2C_SDA_GPIO    2
#define H7000_TOUCH_I2C_SCL_GPIO    3
#define H7000_TOUCH_I2C_SDA_FUNC    3   /* blsp_i2c1 */
#define H7000_TOUCH_I2C_SCL_FUNC    3   /* blsp_i2c1 */
#define H7000_TOUCH_TIMEOUT_MS      100
#define H7000_I2C_INSTANCES         12

#define FTS_REG_CHIP_ID             0xA3
#define FTS_REG_CHIP_ID2            0x9F

static EFI_GUID  mClockGuid = EFI_CLOCK_PROTOCOL_GUID;
static EFI_GUID  mQcomI2cGuid = {
  0xb27ae8b1, 0x3e10, 0x4d07,
  { 0xab, 0x5c, 0xeb, 0x9a, 0x6d, 0xc6, 0xfa, 0x8f }
};
static EFI_GUID  mQcomTlmmGuid = {
  0xad9aec18, 0x7bf0, 0x4809,
  { 0x9e, 0x96, 0x30, 0x12, 0x30, 0x9f, 0x3d, 0xf7 }
};

typedef struct {
  EFI_QCOM_I2C_PROTOCOL  *I2c;
  VOID                   *I2cHandle;
  I2C_SLAVE_CONFIG       Cfg;
} TSC_I2C_DEV;

static EFI_STATUS
InitClock (
  IN EFI_CLOCK_PROTOCOL  *Clock,
  IN CONST CHAR8         *Name
  )
{
  EFI_STATUS  Status;
  UINTN       ClockId = 0;
  BOOLEAN     Enabled = FALSE;

  Status = Clock->GetClockID (Clock, (CHAR8 *)Name, &ClockId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "H7000TscInit: GetClockID(%a) = %r\n", Name, Status));
    return Status;
  }

  Status = Clock->IsClockEnabled (Clock, ClockId, &Enabled);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "H7000TscInit: IsClockEnabled(%a) = %r\n", Name, Status));
    return Status;
  }

  if (!Enabled) {
    Status = Clock->EnableClock (Clock, ClockId);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_INFO, "H7000TscInit: EnableClock(%a) = %r\n", Name, Status));
      return Status;
    }
  }

  DEBUG ((DEBUG_INFO, "H7000TscInit: clock %a %sok\n", Name, Enabled ? "already " : ""));
  return EFI_SUCCESS;
}

static VOID
SetupI2cClocks (
  IN EFI_CLOCK_PROTOCOL  *Clock
  )
{
  EFI_STATUS  Status;
  UINTN       ClockId = 0;
  UINT32      ResultFreq = 0;

  InitClock (Clock, "gcc_blsp1_ahb_clk");
  InitClock (Clock, "gcc_blsp1_qup1_i2c_apps_clk");

  Status = Clock->GetClockID (Clock, "gcc_blsp1_qup1_i2c_apps_clk", &ClockId);
  if (!EFI_ERROR (Status)) {
    Status = Clock->SetClockFreqHz (
                       Clock,
                       ClockId,
                       0x0124F800,                       /* 19.2 MHz */
                       EFI_CLOCK_FREQUENCY_HZ_CLOSEST,
                       &ResultFreq
                       );
    DEBUG ((DEBUG_INFO, "H7000TscInit: qup1 i2c src freq = %u Hz (%r)\n", ResultFreq, Status));
  }
}

static I2C_STATUS
TscI2cRead (
  IN  TSC_I2C_DEV  *Dev,
  IN  UINT16       Reg,
  OUT UINT8        *Buf,
  IN  UINT16       Len
  )
{
  UINT32  Reads = 0;

  return Dev->I2c->Read (
                  Dev->I2cHandle,
                  &Dev->Cfg,
                  Reg,
                  1,
                  Buf,
                  Len,
                  &Reads,
                  H7000_TOUCH_TIMEOUT_MS
                  );
}

static I2C_STATUS
TscI2cWrite (
  IN TSC_I2C_DEV     *Dev,
  IN UINT16          Reg,
  IN CONST UINT8     *Buf,
  IN UINT16          Len
  )
{
  UINT32  Written = 0;

  return Dev->I2c->Write (
                  Dev->I2cHandle,
                  &Dev->Cfg,
                  Reg,
                  1,
                  (UINT8 *)Buf,
                  Len,
                  &Written,
                  H7000_TOUCH_TIMEOUT_MS
                  );
}

static BOOLEAN
TscReadChipId (
  IN  TSC_I2C_DEV  *Dev,
  OUT UINT8        *IdH,
  OUT UINT8        *IdL
  )
{
  UINT8  IdHigh = 0;
  UINT8  IdLow  = 0;

  *IdH = 0;
  *IdL = 0;

  if (TscI2cRead (Dev, FTS_REG_CHIP_ID, &IdHigh, 1) != I2C_SUCCESS) {
    return FALSE;
  }

  if (TscI2cRead (Dev, FTS_REG_CHIP_ID2, &IdLow, 1) != I2C_SUCCESS) {
    return FALSE;
  }

  *IdH = IdHigh;
  *IdL = IdLow;
  return TRUE;
}

static BOOLEAN
TscChipIdValid (
  IN UINT8  IdH,
  IN UINT8  IdL
  )
{
  return (((IdH == 0x81) && (IdL == 0x54)) ||
          ((IdH == 0x10) && (IdL == 0x82)));
}

/**
  Send the FocalTech hid2std command {0xEB, 0xAA, 0x09} and read back the
  3-byte reply (expected EB AA 08).  Used when the chip is still in its
  HID-over-I2C personality after reset.
**/
static VOID
TscHid2Std (
  IN TSC_I2C_DEV  *Dev
  )
{
  UINT8           Cmd[2] = { 0xAA, 0x09 };
  UINT8           Reply[3] = { 0, 0, 0 };
  UINT32          Reads = 0;
  I2C_DESCRIPTOR  Desc;

  (VOID)TscI2cWrite (Dev, 0xEB, Cmd, 2);
  gBS->Stall (10000);

  ZeroMem (&Desc, sizeof (Desc));
  Desc.Buffer = Reply;
  Desc.Length = 3;
  Desc.Flags  = I2C_FLAG_START | I2C_FLAG_READ | I2C_FLAG_STOP;
  (VOID)Dev->I2c->Transfer (
               Dev->I2cHandle,
               &Dev->Cfg,
               &Desc,
               1,
               NULL,
               NULL,
               0,
               &Reads
               );

  DEBUG ((
    DEBUG_INFO,
    "H7000TscInit: hid2std reply %02x %02x %02x\n",
    Reply[0],
    Reply[1],
    Reply[2]
    ));
}

/*
  Probe all UEFI I2C instances for the FT3518 and, if needed, switch it to
  standard I2C mode.  Returns the instance number or -1.
*/
static INTN
TscProbe (
  IN EFI_QCOM_I2C_PROTOCOL  *I2c
  )
{
  TSC_I2C_DEV  Dev;
  UINT32       Idx;
  INTN         Found = -1;

  ZeroMem (&Dev, sizeof (Dev));
  Dev.I2c = I2c;
  Dev.Cfg.BusFrequency         = I2C_FAST_MODE_FREQ_KHZ;
  Dev.Cfg.SlaveAddress         = H7000_TOUCH_I2C_ADDR;
  Dev.Cfg.Mode                 = I2C;
  Dev.Cfg.SlaveMaxClockStretch = 500;
  Dev.Cfg.CoreConfiguration1   = 0;
  Dev.Cfg.CoreConfiguration2   = 0;

  for (Idx = 0; Idx < H7000_I2C_INSTANCES; Idx++) {
    I2C_STATUS  Ist;
    UINT8       IdH = 0;
    UINT8       IdL = 0;
    UINT32      Try;

    Dev.I2cHandle = NULL;
    Ist = I2c->Open (Idx, &Dev.I2cHandle);
    if ((Ist != I2C_SUCCESS) || (Dev.I2cHandle == NULL)) {
      continue;
    }

    /* Does anything answer at 0x38 on this bus? */
    for (Try = 0; Try < 3; Try++) {
      if (TscReadChipId (&Dev, &IdH, &IdL)) {
        break;
      }

      gBS->Stall (20000);
    }

    if (Try >= 3) {
      I2c->Close (Dev.I2cHandle);
      continue;
    }

    /* The chip answered.  Poll its id while its firmware comes up. */
    for (Try = 0; Try < 5; Try++) {
      if (TscChipIdValid (IdH, IdL)) {
        break;
      }

      gBS->Stall (200000);
      if (!TscReadChipId (&Dev, &IdH, &IdL)) {
        break;
      }
    }

    if (!TscChipIdValid (IdH, IdL)) {
      DEBUG ((DEBUG_INFO, "H7000TscInit: i2c%u id %02x%02x -> hid2std\n", Idx, IdH, IdL));
      TscHid2Std (&Dev);

      for (Try = 0; Try < 10; Try++) {
        gBS->Stall (50000);
        if (TscReadChipId (&Dev, &IdH, &IdL) && TscChipIdValid (IdH, IdL)) {
          break;
        }
      }
    }

    if (TscChipIdValid (IdH, IdL)) {
      Found = (INTN)Idx;
      DEBUG ((DEBUG_INFO, "H7000TscInit: FT3518 id %02x%02x on i2c%u\n", IdH, IdL, Idx));
      I2c->Close (Dev.I2cHandle);
      break;
    }

    DEBUG ((DEBUG_INFO, "H7000TscInit: i2c%u unexpected id %02x%02x\n", Idx, IdH, IdL));
    I2c->Close (Dev.I2cHandle);
  }

  return Found;
}

EFI_STATUS
EFIAPI
H7000TscInitEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS              Status;
  EFI_CLOCK_PROTOCOL      *Clock = NULL;
  EFI_QCOM_TLMM_PROTOCOL  *Tlmm = NULL;
  EFI_QCOM_I2C_PROTOCOL   *I2c = NULL;
  UINT32                  GpioCfg;
  INTN                    Instance;

  (VOID)ImageHandle;
  (VOID)SystemTable;

  /*
    TLMM pin setup first: I2C pins must be muxed before any I2C access.
    Mux value 3 = blsp_i2c1 on GPIO2/3 (pinctrl-sdm660 function order:
    gpio, blsp_spi1, blsp_uart1, blsp_i2c1, ...).  Mux value 0 = GPIO on
    GPIO66/67.
  */
  Status = gBS->LocateProtocol (&mQcomTlmmGuid, NULL, (VOID **)&Tlmm);
  if (EFI_ERROR (Status) || (Tlmm == NULL)) {
    DEBUG ((DEBUG_INFO, "H7000TscInit: no TLMM protocol (%r)\n", Status));
    return EFI_SUCCESS;
  }

  GpioCfg = EFI_GPIO_CFG (
              H7000_TOUCH_I2C_SDA_GPIO,
              H7000_TOUCH_I2C_SDA_FUNC,
              GPIO_OUTPUT,
              GPIO_PULL_UP,
              GPIO_2MA
              );
  Tlmm->ConfigGpio (GpioCfg, TLMM_GPIO_ENABLE);
  Tlmm->GpioOut (GpioCfg, GPIO_HIGH_VALUE);

  GpioCfg = EFI_GPIO_CFG (
              H7000_TOUCH_I2C_SCL_GPIO,
              H7000_TOUCH_I2C_SCL_FUNC,
              GPIO_OUTPUT,
              GPIO_PULL_UP,
              GPIO_2MA
              );
  Tlmm->ConfigGpio (GpioCfg, TLMM_GPIO_ENABLE);
  Tlmm->GpioOut (GpioCfg, GPIO_HIGH_VALUE);

  DEBUG ((DEBUG_INFO, "H7000TscInit: i2c1 pins muxed\n"));

  /* Interrupt line: plain input, no pull (the chip drives it). */
  GpioCfg = EFI_GPIO_CFG (
              H7000_TOUCH_IRQ_GPIO,
              0,
              GPIO_INPUT,
              GPIO_NO_PULL,
              GPIO_2MA
              );
  Tlmm->ConfigGpio (GpioCfg, TLMM_GPIO_ENABLE);

  /* Reset pulse: low 2 ms, then high 200 ms. */
  GpioCfg = EFI_GPIO_CFG (
              H7000_TOUCH_RESET_GPIO,
              0,
              GPIO_OUTPUT,
              GPIO_NO_PULL,
              GPIO_2MA
              );
  Tlmm->ConfigGpio (GpioCfg, TLMM_GPIO_ENABLE);
  Tlmm->GpioOut (GpioCfg, GPIO_LOW_VALUE);
  gBS->Stall (2000);
  Tlmm->GpioOut (GpioCfg, GPIO_HIGH_VALUE);
  gBS->Stall (200000);

  DEBUG ((DEBUG_INFO, "H7000TscInit: touch reset done\n"));

  /* Clocks for the QUP1 I2C controller (must stay on for Windows). */
  Status = gBS->LocateProtocol (&mClockGuid, NULL, (VOID **)&Clock);
  if (!EFI_ERROR (Status) && (Clock != NULL)) {
    SetupI2cClocks (Clock);
  } else {
    DEBUG ((DEBUG_INFO, "H7000TscInit: no clock protocol (%r)\n", Status));
  }

  /* Probe / hid2std through the UEFI I2C protocol. */
  Status = gBS->LocateProtocol (&mQcomI2cGuid, NULL, (VOID **)&I2c);
  if (!EFI_ERROR (Status) && (I2c != NULL)) {
    Instance = TscProbe (I2c);
    if (Instance < 0) {
      DEBUG ((DEBUG_INFO, "H7000TscInit: no FT3518 found on I2C\n"));
    }
  } else {
    DEBUG ((DEBUG_INFO, "H7000TscInit: no I2C protocol (%r)\n", Status));
  }

  /* Make sure the I2C clocks are left enabled whatever the I2C DXE did. */
  if (Clock != NULL) {
    SetupI2cClocks (Clock);
  }

  return EFI_SUCCESS;
}
