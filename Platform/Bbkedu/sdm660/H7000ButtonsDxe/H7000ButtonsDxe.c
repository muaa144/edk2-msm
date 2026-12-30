/** @file
  H7000 (BBK S5 / SDM660) physical button driver.

  Produces both EFI_SIMPLE_TEXT_INPUT_PROTOCOL and
  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL on one handle from the PM660/PM660L PMIC
  keys:
    Volume Up   = PM660L SPMI SID 2, GPIO7 RT_STS (0xC610 bit0, active low)
                  -> SCAN_UP
    Volume Down = PM660  SPMI SID 0, PON INT_RT_STS (0x810 bit1)
                  -> SCAN_DOWN
    Power       = PM660  SPMI SID 0, PON INT_RT_STS (0x810 bit0)
                  -> SCAN_SUSPEND

  BDS maps SCAN_UP to the "Simple Init" boot entry (ENABLE_SIMPLE_INIT),
  and the SimpleInit GUI treats SCAN_UP/SCAN_DOWN as navigation and
  SCAN_SUSPEND as Enter.
**/
#include <Uefi.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

#define SPMI_SID_PM660        0
#define SPMI_SID_PM660L       2
#define REG_PON_RT_STS        0x810
#define REG_GPIO7_BASE        0xC600
#define REG_GPIO7_RT_STS      0xC610

#define QSIZE                 16
#define QMASK                 (QSIZE - 1)
#define MAX_KEY_NOTIFIES      16

typedef UINT32 (*SPMI_READ_LONG)(
  VOID    *This,
  UINT32   SlaveId,
  UINT32   AccessPriority,
  UINT32   RegisterAddress,
  UINT8   *Data,
  UINT32   DataLen,
  UINT32  *TotalBytesRead
  );

typedef UINT32 (*SPMI_WRITE_LONG)(
  VOID    *This,
  UINT32   SlaveId,
  UINT32   AccessPriority,
  UINT32   RegisterAddress,
  UINT8   *Data,
  UINT32   DataLen
  );

typedef UINT32 (*SPMI_READ_MODIFY_WRITE_LONG_BYTE)(
  VOID    *This,
  UINT32   SlaveId,
  UINT32   AccessPriority,
  UINT32   RegisterAddress,
  UINT32   WriteData,
  UINT32   Mask,
  UINT8   *DataWritten
  );

typedef struct {
  UINT64                            Revision;
  SPMI_READ_LONG                    ReadLong;
  SPMI_WRITE_LONG                   WriteLong;
  SPMI_READ_MODIFY_WRITE_LONG_BYTE  ReadModifyWriteLongByte;
  VOID                             *Command;
} QCOM_SPMI_PROTOCOL;

typedef struct {
  BOOLEAN                   Used;
  EFI_KEY_DATA              KeyData;
  EFI_KEY_NOTIFY_FUNCTION   Function;
} KEY_NOTIFY_ENTRY;

/* Local GUID copies keep the driver self-contained (no AutoGen GUID symbols). */
static EFI_GUID mSpmiGuid = { 0xfa5f306b, 0xf47d, 0x4ac4,
                              { 0xa4, 0x7d, 0x88, 0x2f, 0x82, 0x04, 0xec, 0x30 } };
static EFI_GUID mSimpleTextInGuid = { 0x387477c1, 0x69c7, 0x11d2,
                                      { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID mSimpleTextInputExGuid = { 0xdd9e7534, 0x7762, 0x4698,
                                           { 0x8c, 0x14, 0xf5, 0x85, 0x17, 0xa6, 0x25, 0xaa } };
static EFI_GUID mExitBootServicesGuid = { 0x27abf055, 0xb1b8, 0x4c26,
                                          { 0x80, 0x48, 0x74, 0xdf, 0xa2, 0x5a, 0x25, 0xba } };

static EFI_SYSTEM_TABLE  *mST;
static EFI_BOOT_SERVICES *mBS;

static QCOM_SPMI_PROTOCOL *mSpmi;

static EFI_INPUT_KEY mQueue[QSIZE];
static UINTN         mHead;
static UINTN         mTail;

static KEY_NOTIFY_ENTRY mNotifies[MAX_KEY_NOTIFIES];

static UINT8   mStable;       /* bit0 = up, bit1 = down, bit2 = power */
static UINT8   mDebounce[3];
static UINT16  mRepeat[3];
static UINTN   mPrintCount;
static EFI_KEY_TOGGLE_STATE mKeyToggleState;

static EFI_EVENT  mTimerEvent;
static EFI_EVENT  mWaitEvent;
static EFI_EVENT  mWaitExEvent;
static EFI_EVENT  mSpmiEvent;
static EFI_EVENT  mExitEvent;
static BOOLEAN    mExitBootServices;
static EFI_SIMPLE_TEXT_INPUT_PROTOCOL    mTextIn;
static EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL mTextInEx;

/* ---------------- tiny console output helper (no PrintLib linked) ------- */

static VOID
PrintAscii (
  IN CONST CHAR8 *Str
  )
{
  CHAR16  Buf[128];
  UINTN   i;

  if ((mST == NULL) || (mST->ConOut == NULL) || (Str == NULL)) {
    return;
  }
  for (i = 0; (i < (sizeof (Buf) / sizeof (Buf[0]) - 1)) && (Str[i] != 0); i++) {
    Buf[i] = (CHAR16)(UINT8)Str[i];
  }
  Buf[i] = 0;
  mST->ConOut->OutputString (mST->ConOut, Buf);
}

static VOID
PrintHexNibble (
  IN UINT8 Nibble
  )
{
  CHAR16  Ch[2];

  Ch[0] = (CHAR16)((Nibble < 10) ? ('0' + Nibble) : ('A' + Nibble - 10));
  Ch[1] = 0;
  mST->ConOut->OutputString (mST->ConOut, Ch);
}

static VOID
PrintHexByte (
  IN UINT8 Value
  )
{
  PrintHexNibble ((UINT8)(Value >> 4));
  PrintHexNibble ((UINT8)(Value & 0x0F));
}

static VOID
PrintHex32 (
  IN UINT32 Value
  )
{
  PrintHexNibble ((UINT8)(Value >> 28));
  PrintHexNibble ((UINT8)((Value >> 24) & 0x0F));
  PrintHexNibble ((UINT8)((Value >> 20) & 0x0F));
  PrintHexNibble ((UINT8)((Value >> 16) & 0x0F));
  PrintHexNibble ((UINT8)((Value >> 12) & 0x0F));
  PrintHexNibble ((UINT8)((Value >> 8) & 0x0F));
  PrintHexNibble ((UINT8)((Value >> 4) & 0x0F));
  PrintHexNibble ((UINT8)(Value & 0x0F));
}

/* ---------------- key notify ---------------- */

static BOOLEAN
IsKeyMatch (
  IN EFI_KEY_DATA  *Registered,
  IN EFI_KEY_DATA  *Input
  )
{
  /* All-zero registration: any keystroke triggers the callback. */
  if ((Registered->Key.ScanCode == 0) &&
      (Registered->Key.UnicodeChar == 0) &&
      (Registered->KeyState.KeyShiftState == 0) &&
      (Registered->KeyState.KeyToggleState == 0))
  {
    return TRUE;
  }

  if ((Registered->Key.ScanCode != Input->Key.ScanCode) ||
      (Registered->Key.UnicodeChar != Input->Key.UnicodeChar))
  {
    return FALSE;
  }

  /* Zero shift/toggle state in the registration means "ignore". */
  if ((Registered->KeyState.KeyShiftState != 0) &&
      (Registered->KeyState.KeyShiftState != Input->KeyState.KeyShiftState))
  {
    return FALSE;
  }

  if ((Registered->KeyState.KeyToggleState != 0) &&
      (Registered->KeyState.KeyToggleState != Input->KeyState.KeyToggleState))
  {
    return FALSE;
  }

  return TRUE;
}

static VOID
InvokeKeyNotifies (
  IN UINT16 ScanCode
  )
{
  EFI_KEY_DATA  KeyData;
  UINTN         i;

  KeyData.Key.ScanCode            = ScanCode;
  KeyData.Key.UnicodeChar         = 0;
  KeyData.KeyState.KeyShiftState  = 0;
  KeyData.KeyState.KeyToggleState = 0;

  for (i = 0; i < MAX_KEY_NOTIFIES; i++) {
    if (mNotifies[i].Used && IsKeyMatch (&mNotifies[i].KeyData, &KeyData)) {
      EFI_KEY_NOTIFY_FUNCTION  Function;

      Function = mNotifies[i].Function;
      if (Function != NULL) {
        Function (&KeyData);
      }
    }
  }
}

/* ---------------- key queue ---------------- */

static VOID
SignalWaitEvents (
  VOID
  )
{
  if (mWaitEvent != NULL) {
    mBS->SignalEvent (mWaitEvent);
  }
  if (mWaitExEvent != NULL) {
    mBS->SignalEvent (mWaitExEvent);
  }
}

static VOID
PrintKey (
  IN CONST CHAR8 *Name
  )
{
  if (mPrintCount >= 16) {
    return;
  }
  mPrintCount++;
  PrintAscii ("H7000Buttons: key ");
  PrintAscii (Name);
  PrintAscii ("\r\n");
}

static VOID
EnqueueKey (
  IN UINT16        ScanCode,
  IN CONST CHAR8  *Name
  )
{
  UINTN  Next;

  Next = (mTail + 1) & QMASK;
  if (Next != mHead) {
    mQueue[mTail].ScanCode    = ScanCode;
    mQueue[mTail].UnicodeChar = 0;
    mTail = Next;
    SignalWaitEvents ();
  }

  PrintKey (Name);
  InvokeKeyNotifies (ScanCode);
}

/* ---------------- SPMI key polling ---------------- */

static UINT32
SpmiReadByte (
  IN  UINT32  Sid,
  IN  UINT32  Reg,
  OUT UINT8  *Value
  )
{
  UINT32  Res;
  UINT32  Total;
  UINT8   Data;

  if ((mSpmi == NULL) || (Value == NULL)) {
    return 0xFFFFFFFF;
  }
  Data  = 0;
  Total = 0;
  Res   = mSpmi->ReadLong (mSpmi, Sid, 0, Reg, &Data, 1, &Total);
  *Value = Data;
  return Res;
}

static UINT32
SpmiRmwByte (
  IN UINT32  Sid,
  IN UINT32  Reg,
  IN UINT8   Value,
  IN UINT8   Mask,
  OUT UINT8 *Written OPTIONAL
  )
{
  UINT8  DataWritten;

  if ((mSpmi == NULL) || (mSpmi->ReadModifyWriteLongByte == NULL)) {
    return 0xFFFFFFFF;
  }
  DataWritten = 0;
  return mSpmi->ReadModifyWriteLongByte (
                  mSpmi, Sid, 0, Reg, (UINT32)Value, (UINT32)Mask, &DataWritten );
}

/* Configure PM660L GPIO7 as digital input with 30uA pull-up (VIN0, output
   buffer off), matching ButtonsLib EnableInput(PM_DEVICE_1, 7). */
static UINT32
ConfigureVolumeUpGpio (
  VOID
  )
{
  UINT32  Res;
  UINT32  Base;

  Base = REG_GPIO7_BASE;
  Res  = SpmiRmwByte (SPMI_SID_PM660L, Base + 0x40, 0x00, 0x03, NULL); /* mode_ctl: input */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x41, 0x00, 0x07, NULL); /* dig_vin_ctl: VIN0 */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x42, 0x00, 0x07, NULL); /* dig_pull_ctl: pull-up 30uA */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x45, 0x00, 0x03, NULL); /* dig_out_ctl: output off */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x43, 0x00, 0x87, NULL); /* dig_in_ctl: DTEST off */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x44, 0x00, 0x80, NULL); /* dig_out_src_ctl: no invert */
  Res |= SpmiRmwByte (SPMI_SID_PM660L, Base + 0x46, 0x80, 0x80, NULL); /* en_ctl: enable */
  return Res;
}

static VOID
PollKeys (
  VOID
  )
{
  UINT8   Pon;
  UINT8   Gpio;
  UINT32  Res1;
  UINT32  Res2;
  UINT8   Raw[3];
  UINTN   i;

  if ((mSpmi == NULL) || mExitBootServices) {
    return;
  }

  Pon  = 0;
  Gpio = 0;
  Res1 = SpmiReadByte (SPMI_SID_PM660, REG_PON_RT_STS, &Pon);
  Res2 = SpmiReadByte (SPMI_SID_PM660L, REG_GPIO7_RT_STS, &Gpio);
  if ((Res1 != 0) || (Res2 != 0)) {
    /* transient SPMI failure: treat as no change */
    return;
  }

  Raw[0] = (UINT8)((Gpio & 0x01) == 0); /* volume up, active low */
  Raw[1] = (UINT8)((Pon  & 0x02) != 0); /* volume down, pon resin */
  Raw[2] = (UINT8)((Pon  & 0x01) != 0); /* power, pon kpdpwr */

  for (i = 0; i < 3; i++) {
    UINT8  Cur;
    UINT8  Old;

    Old = (UINT8)((mStable >> i) & 1);
    Cur = (Raw[i] != 0) ? 1 : 0;

    if (Cur != Old) {
      if (mDebounce[i] < 255) {
        mDebounce[i]++;
      }
      if (mDebounce[i] >= 3) {
        mDebounce[i] = 0;
        mStable = (UINT8)((mStable & ~(1U << i)) | (Cur << i));
        if (Cur) {
          mRepeat[i] = 0;
          if (i == 0) {
            EnqueueKey (SCAN_UP, "UP");
          } else if (i == 1) {
            EnqueueKey (SCAN_DOWN, "DOWN");
          } else {
            EnqueueKey (SCAN_SUSPEND, "POWER");
          }
        }
      }
    } else {
      mDebounce[i] = 0;
    }

    /* auto repeat for volume up/down while held (after 800ms, every 200ms) */
    if ((i < 2) && (((mStable >> i) & 1) != 0)) {
      if (mRepeat[i] < 0xFFFF) {
        mRepeat[i]++;
      }
      if (mRepeat[i] == 40) {
        EnqueueKey ((i == 0) ? SCAN_UP : SCAN_DOWN, (i == 0) ? "UP" : "DOWN");
      } else if ((mRepeat[i] > 40) && (((mRepeat[i] - 40) % 10) == 0)) {
        EnqueueKey ((i == 0) ? SCAN_UP : SCAN_DOWN, (i == 0) ? "UP" : "DOWN");
      }
    } else {
      mRepeat[i] = 0;
    }
  }
}

static VOID
EFIAPI
TimerNotify (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  PollKeys ();
}

static VOID
EFIAPI
WaitNotify (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  if (mHead != mTail) {
    mBS->SignalEvent (Event);
  }
}

static VOID
EFIAPI
ExitBootServicesNotify (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  mExitBootServices = TRUE;
  if (mTimerEvent != NULL) {
    mBS->SetTimer (mTimerEvent, TimerCancel, 0);
  }
}

static VOID
EFIAPI
SpmiReadyNotify (
  IN EFI_EVENT  Event,
  IN VOID      *Context
  )
{
  EFI_STATUS  Status;
  UINT8       Pon;
  UINT8       Gpio;
  UINT32      Res1;
  UINT32      Res2;

  if (mSpmi != NULL) {
    return;
  }
  Status = mBS->LocateProtocol (&mSpmiGuid, NULL, (VOID **)&mSpmi);
  if (EFI_ERROR (Status) || (mSpmi == NULL)) {
    mSpmi = NULL;
    return;
  }

  Res2 = ConfigureVolumeUpGpio ();

  Pon  = 0;
  Gpio = 0;
  Res1 = SpmiReadByte (SPMI_SID_PM660, REG_PON_RT_STS, &Pon);
  Res2 |= SpmiReadByte (SPMI_SID_PM660L, REG_GPIO7_RT_STS, &Gpio);

  PrintAscii ("H7000Buttons: spmi ok pon(r=");
  PrintHex32 (Res1);
  PrintAscii (",v=0x");
  PrintHexByte (Pon);
  PrintAscii (") gpio7(r=");
  PrintHex32 (Res2);
  PrintAscii (",v=0x");
  PrintHexByte (Gpio);
  PrintAscii (")\r\n");
}

/* ---------------- SimpleTextInput implementation ---------------- */

static EFI_STATUS
EFIAPI
TextInReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  mHead = 0;
  mTail = 0;
  mStable = 0;
  mDebounce[0] = 0;
  mDebounce[1] = 0;
  mDebounce[2] = 0;
  mRepeat[0] = 0;
  mRepeat[1] = 0;
  mRepeat[2] = 0;
  return EFI_SUCCESS;
}

static EFI_STATUS
EFIAPI
TextInReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (mHead == mTail) {
    return EFI_NOT_READY;
  }
  *Key = mQueue[mHead];
  mHead = (mHead + 1) & QMASK;
  if (mHead != mTail) {
    SignalWaitEvents ();
  }
  return EFI_SUCCESS;
}

/* ---------------- SimpleTextInputEx implementation ---------------- */

static EFI_STATUS
EFIAPI
TextInExReset (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  return TextInReset (&mTextIn, ExtendedVerification);
}

static EFI_STATUS
EFIAPI
TextInExReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  EFI_STATUS  Status;

  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  KeyData->KeyState.KeyShiftState  = 0;
  KeyData->KeyState.KeyToggleState = 0;

  Status = TextInReadKeyStroke (&mTextIn, &KeyData->Key);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  KeyData->KeyState.KeyToggleState = mKeyToggleState;
  return EFI_SUCCESS;
}

static EFI_STATUS
EFIAPI
TextInExSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN EFI_KEY_TOGGLE_STATE               *KeyToggleState
  )
{
  if (KeyToggleState == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((*KeyToggleState & EFI_TOGGLE_STATE_VALID) != EFI_TOGGLE_STATE_VALID) {
    return EFI_UNSUPPORTED;
  }
  mKeyToggleState = *KeyToggleState;
  return EFI_SUCCESS;
}

static EFI_STATUS
EFIAPI
TextInExRegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  UINTN  i;

  if ((KeyData == NULL) || (NotifyHandle == NULL) || (KeyNotificationFunction == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  for (i = 0; i < MAX_KEY_NOTIFIES; i++) {
    if (mNotifies[i].Used &&
        IsKeyMatch (&mNotifies[i].KeyData, KeyData) &&
        (mNotifies[i].Function == KeyNotificationFunction))
    {
      *NotifyHandle = (VOID *)&mNotifies[i];
      return EFI_SUCCESS;
    }
  }

  for (i = 0; i < MAX_KEY_NOTIFIES; i++) {
    if (!mNotifies[i].Used) {
      mNotifies[i].Used     = TRUE;
      mNotifies[i].KeyData  = *KeyData;
      mNotifies[i].Function = KeyNotificationFunction;
      *NotifyHandle         = (VOID *)&mNotifies[i];
      return EFI_SUCCESS;
    }
  }

  return EFI_OUT_OF_RESOURCES;
}

static EFI_STATUS
EFIAPI
TextInExUnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  UINTN  i;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  for (i = 0; i < MAX_KEY_NOTIFIES; i++) {
    if (mNotifies[i].Used && ((VOID *)&mNotifies[i] == NotificationHandle)) {
      mNotifies[i].Used     = FALSE;
      mNotifies[i].Function = NULL;
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

/* ---------------- driver entry ---------------- */

EFI_STATUS
EFIAPI
H7000ButtonsEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  Handle;

  mST = SystemTable;
  mBS = SystemTable->BootServices;

  Status = mBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_CALLBACK,
                  WaitNotify,
                  NULL,
                  &mWaitEvent
                  );
  if (EFI_ERROR (Status)) {
    return EFI_SUCCESS;
  }

  Status = mBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_CALLBACK,
                  WaitNotify,
                  NULL,
                  &mWaitExEvent
                  );
  if (EFI_ERROR (Status)) {
    return EFI_SUCCESS;
  }

  mTextIn.Reset         = TextInReset;
  mTextIn.ReadKeyStroke = TextInReadKeyStroke;
  mTextIn.WaitForKey    = mWaitEvent;

  mTextInEx.Reset              = TextInExReset;
  mTextInEx.ReadKeyStrokeEx    = TextInExReadKeyStroke;
  mTextInEx.WaitForKeyEx       = mWaitExEvent;
  mTextInEx.SetState           = TextInExSetState;
  mTextInEx.RegisterKeyNotify  = TextInExRegisterKeyNotify;
  mTextInEx.UnregisterKeyNotify = TextInExUnregisterKeyNotify;

  Handle = NULL;
  Status = mBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &mSimpleTextInGuid,
                  &mTextIn,
                  &mSimpleTextInputExGuid,
                  &mTextInEx,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    PrintAscii ("H7000Buttons: install SimpleTextIn/Ex failed\r\n");
    return EFI_SUCCESS;
  }
  PrintAscii ("H7000Buttons: SimpleTextIn+Ex installed\r\n");

  Status = mBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  TimerNotify,
                  NULL,
                  &mTimerEvent
                  );
  if (!EFI_ERROR (Status)) {
    mBS->SetTimer (mTimerEvent, TimerPeriodic, 200000); /* 20 ms */
  }

  Status = mBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  ExitBootServicesNotify,
                  NULL,
                  &mExitBootServicesGuid,
                  &mExitEvent
                  );

  Status = mBS->LocateProtocol (&mSpmiGuid, NULL, (VOID **)&mSpmi);
  if (!EFI_ERROR (Status) && (mSpmi != NULL)) {
    SpmiReadyNotify (NULL, NULL);
  } else {
    mSpmi = NULL;
    PrintAscii ("H7000Buttons: waiting for SPMI protocol\r\n");
    Status = mBS->CreateEvent (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    SpmiReadyNotify,
                    NULL,
                    &mSpmiEvent
                    );
    if (!EFI_ERROR (Status)) {
      mBS->RegisterProtocolNotify (&mSpmiGuid, mSpmiEvent, &Handle);
    }
  }

  return EFI_SUCCESS;
}
