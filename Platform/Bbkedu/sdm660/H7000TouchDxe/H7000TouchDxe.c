/** @file
  H7000 (BBK S5 / SDM660) FocalTech FT3518 touch driver.

  Polls the FocalTech FT3518 (I2C address 0x38, BLSP1 QUP1 i2c@c175000)
  through the prebuilt Qualcomm I2C DXE protocol and publishes
  EFI_ABSOLUTE_POINTER_PROTOCOL so SimpleInit can read touch input.

  Reset GPIO : TLMM GPIO 66
  IRQ GPIO   : TLMM GPIO 67 (not used, the chip is polled)
  Coordinates: 1600 x 2176 (portrait, same as the display)
**/
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/EFII2C.h>
#include <Protocol/EFITlmm.h>

#define H7000_TOUCH_I2C_ADDR        0x38
#define H7000_TOUCH_RESET_GPIO      66
#define H7000_TOUCH_IRQ_GPIO        67
#define H7000_TOUCH_MAX_X           1600
#define H7000_TOUCH_MAX_Y           2176
#define H7000_TOUCH_MAX_Z           255
#define H7000_TOUCH_MAX_POINTS      10
#define H7000_TOUCH_POINT_LEN       6
#define H7000_TOUCH_BUF_SIZE        (H7000_TOUCH_MAX_POINTS * H7000_TOUCH_POINT_LEN + 3)
#define H7000_TOUCH_TIMEOUT_MS      100
#define H7000_I2C_INSTANCES         12

#define FTS_REG_CHIP_ID             0xA3
#define FTS_REG_CHIP_ID2            0x9F
#define FTS_REG_TOUCH_DATA          0x01
#define FTS_CMD_START1              0x55
#define FTS_CMD_START2              0xAA
#define FTS_CMD_READ_ID             0x90
#define FTS_CMD_READ_ID_INCELL_LEN  1

#define FTS_EVENT_DOWN              0
#define FTS_EVENT_UP                1
#define FTS_EVENT_CONTACT           2
#define FTS_MAX_ID                  0x0A

typedef struct {
  EFI_QCOM_I2C_PROTOCOL         *I2c;
  VOID                          *I2cHandle;
  I2C_SLAVE_CONFIG              Cfg;
  EFI_ABSOLUTE_POINTER_PROTOCOL AbsPtr;
  EFI_ABSOLUTE_POINTER_MODE     Mode;
  EFI_EVENT                     WaitEvent;
  UINT32                        Instance;
  BOOLEAN                       Ready;
  UINT64                        LastX;
  UINT64                        LastY;
  BOOLEAN                       WasDown;
  UINT32                        DownLogCount;
} H7000_TOUCH_DEV;

static H7000_TOUCH_DEV  mTouch;
static EFI_GUID         mQcomI2cGuid       = { 0xb27ae8b1, 0x3e10, 0x4d07,
                                               { 0xab, 0x5c, 0xeb, 0x9a, 0x6d, 0xc6, 0xfa, 0x8f } };
static EFI_GUID         mQcomTlmmGuid      = { 0xad9aec18, 0x7bf0, 0x4809,
                                               { 0x9e, 0x96, 0x30, 0x12, 0x30, 0x9f, 0x3d, 0xf7 } };
static EFI_GUID         mAbsPointerGuid    = { 0x8d59d32b, 0xc655, 0x4ae9,
                                               { 0x9b, 0x15, 0xf2, 0x59, 0x04, 0x99, 0x2a, 0x43 } };

#define H7000_TOUCH_FROM_THIS(a) \
  BASE_CR (a, H7000_TOUCH_DEV, AbsPtr)

static I2C_STATUS
TouchI2cRead (
  IN  H7000_TOUCH_DEV  *Dev,
  IN  UINT16           Reg,
  OUT UINT8            *Buf,
  IN  UINT16           Len
  )
{
  UINT32 Reads = 0;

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
TouchI2cWrite (
  IN H7000_TOUCH_DEV  *Dev,
  IN UINT16           Reg,
  IN CONST UINT8      *Buf,
  IN UINT16           Len
  )
{
  UINT32 Written = 0;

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
TouchReadChipId (
  IN  H7000_TOUCH_DEV  *Dev,
  OUT UINT8            *IdH,
  OUT UINT8            *IdL
  )
{
  UINT8 IdHigh = 0;
  UINT8 IdLow  = 0;

  *IdH = 0;
  *IdL = 0;

  if (TouchI2cRead (Dev, FTS_REG_CHIP_ID, &IdHigh, 1) != I2C_SUCCESS) {
    return FALSE;
  }

  if (TouchI2cRead (Dev, FTS_REG_CHIP_ID2, &IdLow, 1) != I2C_SUCCESS) {
    return FALSE;
  }

  *IdH = IdHigh;
  *IdL = IdLow;
  return TRUE;
}

static BOOLEAN
TouchChipIdValid (
  IN UINT8  IdH,
  IN UINT8  IdL
  )
{
  /* FT3518 (first entry of FTS_CHIP_TYPE_MAPPING) and the alternate mapping */
  return (((IdH == 0x81) && (IdL == 0x54)) ||
          ((IdH == 0x10) && (IdL == 0x82)));
}

static VOID
TouchEnterHid2Std (
  IN H7000_TOUCH_DEV  *Dev
  )
{
  UINT8            Cmd[2] = { 0xAA, 0x09 };
  UINT8            Reply[3] = { 0, 0, 0 };
  UINT32           Reads = 0;
  I2C_DESCRIPTOR   Desc;

  /* Write 0xEB, 0xAA, 0x09 */
  TouchI2cWrite (Dev, 0xEB, Cmd, 2);
  gBS->Stall (10000);

  /* Read 3 bytes without register offset */
  Desc.Buffer = Reply;
  Desc.Length = 3;
  Desc.Flags  = I2C_FLAG_START | I2C_FLAG_READ | I2C_FLAG_STOP;
  Dev->I2c->Transfer (
             Dev->I2cHandle,
             &Dev->Cfg,
             &Desc,
             1,
             NULL,
             NULL,
             0,
             &Reads
             );
}

static EFI_STATUS
TouchReadBootId (
  IN  H7000_TOUCH_DEV  *Dev,
  OUT UINT8            *IdH,
  OUT UINT8            *IdL
  )
{
  UINT8 Start[2] = { FTS_CMD_START1, FTS_CMD_START2 };
  UINT8 Reply[2] = { 0, 0 };
  UINT32 Reads = 0;

  if (TouchI2cWrite (Dev, Start[0], &Start[1], 1) != I2C_SUCCESS) {
    return EFI_DEVICE_ERROR;
  }

  gBS->Stall (12000);

  if (Dev->I2c->Read (
                   Dev->I2cHandle,
                   &Dev->Cfg,
                   FTS_CMD_READ_ID,
                   1,
                   Reply,
                   2,
                   &Reads,
                   H7000_TOUCH_TIMEOUT_MS
                   ) != I2C_SUCCESS) {
    return EFI_DEVICE_ERROR;
  }

  *IdH = Reply[0];
  *IdL = Reply[1];
  return EFI_SUCCESS;
}

static EFI_STATUS
EFIAPI
TouchGetState (
  IN  EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  OUT EFI_ABSOLUTE_POINTER_STATE     *State
  )
{
  H7000_TOUCH_DEV *Dev;
  UINT8           Buf[H7000_TOUCH_BUF_SIZE];
  UINT8           PointNum;
  UINTN           i;
  UINTN           Base;
  UINT8           Id;
  UINT8           Event;
  UINT32          X;
  UINT32          Y;
  UINT8           Pressure;
  BOOLEAN         Active;
  I2C_STATUS      Status;
  UINT32          Reads;

  if ((This == NULL) || (State == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Dev = H7000_TOUCH_FROM_THIS (This);
  if (!Dev->Ready) {
    return EFI_DEVICE_ERROR;
  }

  ZeroMem (Buf, sizeof (Buf));
  Buf[0] = FTS_REG_TOUCH_DATA;
  Reads  = 0;

  Status = Dev->I2c->Read (
                   Dev->I2cHandle,
                   &Dev->Cfg,
                   FTS_REG_TOUCH_DATA,
                   1,
                   Buf + 1,
                   (UINT16)(H7000_TOUCH_BUF_SIZE - 1),
                   &Reads,
                   H7000_TOUCH_TIMEOUT_MS
                   );
  if (Status != I2C_SUCCESS) {
    return EFI_NOT_READY;
  }

  PointNum = (UINT8)(Buf[2] & 0x0F);
  if (PointNum > H7000_TOUCH_MAX_POINTS) {
    return EFI_NOT_READY;
  }

  /* In-cell sanity check from the Linux driver */
  if ((PointNum == 0x0F) && (Buf[2] == 0xFF) && (Buf[3] == 0xFF) &&
      (Buf[4] == 0xFF) && (Buf[5] == 0xFF) && (Buf[6] == 0xFF)) {
    return EFI_NOT_READY;
  }

  Active   = FALSE;
  X        = 0;
  Y        = 0;
  Pressure = 0;

  if (PointNum != 0) {
    for (i = 0; i < H7000_TOUCH_MAX_POINTS; i++) {
      Base = i * H7000_TOUCH_POINT_LEN;
      Id   = (UINT8)(Buf[5 + Base] >> 4);
      if (Id >= FTS_MAX_ID) {
        break;
      }

      Event = (UINT8)(Buf[3 + Base] >> 6);
      if ((Event == FTS_EVENT_DOWN) || (Event == FTS_EVENT_CONTACT)) {
        X        = ((UINT32)(Buf[3 + Base] & 0x0F) << 8) | Buf[4 + Base];
        Y        = ((UINT32)(Buf[5 + Base] & 0x0F) << 8) | Buf[6 + Base];
        Pressure = Buf[7 + Base];
        Active   = TRUE;
        break;
      }
    }
  }

  if (!Active) {
    if (Dev->WasDown) {
      Dev->WasDown = FALSE;
      State->CurrentX      = Dev->LastX;
      State->CurrentY      = Dev->LastY;
      State->CurrentZ      = 0;
      State->ActiveButtons = 0;
      return EFI_SUCCESS;
    }

    return EFI_NOT_READY;
  }

  if (X > H7000_TOUCH_MAX_X) {
    X = H7000_TOUCH_MAX_X;
  }

  if (Y > H7000_TOUCH_MAX_Y) {
    Y = H7000_TOUCH_MAX_Y;
  }

  if (Dev->WasDown && (Dev->LastX == X) && (Dev->LastY == Y)) {
    return EFI_NOT_READY;
  }

  if (!Dev->WasDown) {
    if (Dev->DownLogCount < 16) {
      DEBUG ((
        DEBUG_INFO,
        "H7000Touch: down x=%d y=%d n=%d p=%d\n",
        X,
        Y,
        PointNum,
        Pressure
        ));
      Dev->DownLogCount++;
    }
  }

  Dev->LastX     = X;
  Dev->LastY     = Y;
  Dev->WasDown   = TRUE;

  State->CurrentX      = X;
  State->CurrentY      = Y;
  State->CurrentZ      = Pressure;
  State->ActiveButtons = EFI_ABSP_TouchActive;
  return EFI_SUCCESS;
}

static EFI_STATUS
EFIAPI
TouchReset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL  *This,
  IN BOOLEAN                        ExtendedVerification
  )
{
  H7000_TOUCH_DEV *Dev;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Dev = H7000_TOUCH_FROM_THIS (This);
  Dev->LastX   = 0;
  Dev->LastY   = 0;
  Dev->WasDown = FALSE;
  (VOID)ExtendedVerification;
  return Dev->Ready ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

static VOID
EFIAPI
TouchWaitNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  H7000_TOUCH_DEV             *Dev = (H7000_TOUCH_DEV *)Context;
  EFI_ABSOLUTE_POINTER_STATE  State;

  if ((Dev != NULL) && Dev->Ready &&
      (TouchGetState (&Dev->AbsPtr, &State) == EFI_SUCCESS)) {
    gBS->SignalEvent (Event);
  }
}

EFI_STATUS
EFIAPI
H7000TouchEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_QCOM_I2C_PROTOCOL  *I2c;
  EFI_QCOM_TLMM_PROTOCOL *Tlmm;
  EFI_STATUS             Status;
  UINT32                 GpioCfg;
  UINT32                 Idx;
  UINT8                  IdH;
  UINT8                  IdL;
  BOOLEAN                ChipValid;

  (VOID)SystemTable;

  Status = gBS->LocateProtocol (&mQcomI2cGuid, NULL, (VOID **)&I2c);
  if (EFI_ERROR (Status) || (I2c == NULL)) {
    DEBUG ((DEBUG_ERROR, "H7000Touch: no I2C protocol (%r)\n", Status));
    return EFI_SUCCESS;
  }

  Status = gBS->LocateProtocol (&mQcomTlmmGuid, NULL, (VOID **)&Tlmm);
  if (EFI_ERROR (Status) || (Tlmm == NULL)) {
    DEBUG ((DEBUG_ERROR, "H7000Touch: no TLMM protocol (%r)\n", Status));
    return EFI_SUCCESS;
  }

  /* Put the touch controller into a known state: reset low -> high */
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

  /* Interrupt line as input with pull-up (unused, chip is polled) */
  GpioCfg = EFI_GPIO_CFG (
              H7000_TOUCH_IRQ_GPIO,
              0,
              GPIO_INPUT,
              GPIO_PULL_UP,
              GPIO_2MA
              );
  Tlmm->ConfigGpio (GpioCfg, TLMM_GPIO_ENABLE);

  ZeroMem (&mTouch, sizeof (mTouch));
  mTouch.I2c = I2c;
  mTouch.Cfg.BusFrequency         = I2C_FAST_MODE_FREQ_KHZ;
  mTouch.Cfg.SlaveAddress         = H7000_TOUCH_I2C_ADDR;
  mTouch.Cfg.Mode                 = I2C;
  mTouch.Cfg.SlaveMaxClockStretch = 500;
  mTouch.Cfg.CoreConfiguration1   = 0;
  mTouch.Cfg.CoreConfiguration2   = 0;

  ChipValid = FALSE;
  for (Idx = 0; Idx < H7000_I2C_INSTANCES; Idx++) {
    VOID      *Handle = NULL;
    I2C_STATUS Ist;
    UINT32     Try;

    Ist = I2c->Open (Idx, &Handle);
    if ((Ist != I2C_SUCCESS) || (Handle == NULL)) {
      continue;
    }

    mTouch.I2cHandle = Handle;
    IdH              = 0;
    IdL              = 0;

    /* First check if anything answers at 0x38 on this bus. */
    for (Try = 0; Try < 3; Try++) {
      if (TouchReadChipId (&mTouch, &IdH, &IdL)) {
        break;
      }

      gBS->Stall (20000);
    }

    if (Try >= 3) {
      DEBUG ((DEBUG_INFO, "H7000Touch: i2c%d no response\n", Idx));
      I2c->Close (Handle);
      mTouch.I2cHandle = NULL;
      continue;
    }

    /* The chip answers; poll its ID while its firmware comes up. */
    for (Try = 0; Try < 5; Try++) {
      if (TouchChipIdValid (IdH, IdL)) {
        break;
      }

      gBS->Stall (200000);
      if (!TouchReadChipId (&mTouch, &IdH, &IdL)) {
        break;
      }
    }

    if (!TouchChipIdValid (IdH, IdL)) {
      DEBUG ((
        DEBUG_INFO,
        "H7000Touch: i2c%d id %02x%02x\n",
        Idx,
        IdH,
        IdL
        ));

      /* Try the HID-to-standard-I2C command and the boot ID path once */
      TouchEnterHid2Std (&mTouch);
      if (!TouchReadChipId (&mTouch, &IdH, &IdL) ||
          !TouchChipIdValid (IdH, IdL)) {
        if (TouchReadBootId (&mTouch, &IdH, &IdL) == EFI_SUCCESS) {
          DEBUG ((
            DEBUG_INFO,
            "H7000Touch: i2c%d boot id %02x%02x\n",
            Idx,
            IdH,
            IdL
            ));
        }
      }
    }

    if (TouchChipIdValid (IdH, IdL)) {
      ChipValid        = TRUE;
      mTouch.Instance  = Idx;
      break;
    }

    I2c->Close (Handle);
    mTouch.I2cHandle = NULL;
  }

  if (!ChipValid) {
    DEBUG ((DEBUG_ERROR, "H7000Touch: no FT3518 found\n"));
    return EFI_SUCCESS;
  }

  DEBUG ((
    DEBUG_INFO,
    "H7000Touch: FT chip %02x%02x on i2c%d\n",
    IdH,
    IdL,
    mTouch.Instance
    ));

  mTouch.Mode.AbsoluteMinX  = 0;
  mTouch.Mode.AbsoluteMinY  = 0;
  mTouch.Mode.AbsoluteMinZ  = 0;
  mTouch.Mode.AbsoluteMaxX  = H7000_TOUCH_MAX_X;
  mTouch.Mode.AbsoluteMaxY  = H7000_TOUCH_MAX_Y;
  mTouch.Mode.AbsoluteMaxZ  = H7000_TOUCH_MAX_Z;
  mTouch.Mode.Attributes    = EFI_ABSP_SupportsPressureAsZ;

  mTouch.AbsPtr.Reset        = TouchReset;
  mTouch.AbsPtr.GetState     = TouchGetState;
  mTouch.AbsPtr.Mode         = &mTouch.Mode;
  mTouch.AbsPtr.WaitForInput = NULL;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_CALLBACK,
                  TouchWaitNotify,
                  &mTouch,
                  &mTouch.WaitEvent
                  );
  if (!EFI_ERROR (Status)) {
    mTouch.AbsPtr.WaitForInput = mTouch.WaitEvent;
  }

  mTouch.Ready = TRUE;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &ImageHandle,
                  &mAbsPointerGuid,
                  &mTouch.AbsPtr,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "H7000Touch: install failed (%r)\n", Status));
    mTouch.Ready = FALSE;
    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_INFO, "H7000Touch: installed\n"));
  return EFI_SUCCESS;
}
