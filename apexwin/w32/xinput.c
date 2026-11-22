/*
 * xinput.c - game controllers for Windows programs (Milestone 38): XInput (xinput1_1..1_4, xinput9_1_0)
 * and winmm's joystick calls (joyGetPosEx and friends), both reading the USB game controllers the
 * kernel found (drivers/usb/usbhid.c, Joy*). XInput's four players are the first four controllers;
 * any controller works there, laid out like an Xbox pad. Rumble isn't sent to the pads yet.
 */
#include "w32.h"

#define ERROR_DEVICE_NOT_CONNECTED_ 1167
#define ERROR_EMPTY_ 4306
#ifndef ERROR_BAD_ARGUMENTS
#define ERROR_BAD_ARGUMENTS 160
#endif
#pragma pack(push, 1)
typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XINPUT_GAMEPAD;
#pragma pack(pop)
typedef struct { DWORD dwPacketNumber; XINPUT_GAMEPAD Gamepad; } XINPUT_STATE;
typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XINPUT_VIBRATION;
typedef struct { BYTE Type, SubType; WORD Flags; XINPUT_GAMEPAD Gamepad; XINPUT_VIBRATION Vibration; } XINPUT_CAPABILITIES;
typedef struct { BYTE BatteryType, BatteryLevel; } XINPUT_BATTERY_INFORMATION;

static BOOL Enabled = TRUE;

/* the controller slot of a player (0-3), or -1 */
static LONG Slot(ULONG Player, ULONG Count)
{
    ULONG n = 0;
    JOY_INFO in;
    for (ULONG i = 0; i < Count; i++)
        if (JoyGetInfo(i, &in)) { if (n == Player) return (LONG)i; n++; }
    return -1;
}

DWORD WINAPI xinput_XInputGetState(DWORD Player, XINPUT_STATE *State)
{
    if (Player > 3 || !State) return ERROR_BAD_ARGUMENTS;
    LONG s = Slot(Player, JoyCount());
    JOY_XINPUT x;
    if (s < 0 || !JoyGetXInput((ULONG)s, &x)) return ERROR_DEVICE_NOT_CONNECTED_;
    memset(State, 0, sizeof(*State));
    State->dwPacketNumber = x.Packet;
    if (!Enabled) return ERROR_SUCCESS;                 /* XInputEnable(FALSE): neutral */
    State->Gamepad.wButtons = x.Buttons;
    State->Gamepad.bLeftTrigger = x.LeftTrigger;
    State->Gamepad.bRightTrigger = x.RightTrigger;
    State->Gamepad.sThumbLX = x.LX;
    State->Gamepad.sThumbLY = x.LY;
    State->Gamepad.sThumbRX = x.RX;
    State->Gamepad.sThumbRY = x.RY;
    return ERROR_SUCCESS;
}
DWORD WINAPI xinput_XInputGetStateEx(DWORD Player, XINPUT_STATE *State) { return xinput_XInputGetState(Player, State); }

DWORD WINAPI xinput_XInputSetState(DWORD Player, XINPUT_VIBRATION *V)
{
    UNREFERENCED_PARAMETER(V);
    if (Player > 3) return ERROR_BAD_ARGUMENTS;
    return Slot(Player, JoyCount()) < 0 ? ERROR_DEVICE_NOT_CONNECTED_ : ERROR_SUCCESS;
}

DWORD WINAPI xinput_XInputGetCapabilities(DWORD Player, DWORD Flags, XINPUT_CAPABILITIES *Caps)
{
    UNREFERENCED_PARAMETER(Flags);
    if (Player > 3 || !Caps) return ERROR_BAD_ARGUMENTS;
    if (Slot(Player, JoyCount()) < 0) return ERROR_DEVICE_NOT_CONNECTED_;
    memset(Caps, 0, sizeof(*Caps));
    Caps->Type = 1;                                      /* XINPUT_DEVTYPE_GAMEPAD */
    Caps->SubType = 1;                                   /* XINPUT_DEVSUBTYPE_GAMEPAD */
    Caps->Gamepad.wButtons = 0xF3FF;                     /* everything a pad has */
    Caps->Gamepad.bLeftTrigger = Caps->Gamepad.bRightTrigger = 255;
    Caps->Gamepad.sThumbLX = Caps->Gamepad.sThumbLY = Caps->Gamepad.sThumbRX = Caps->Gamepad.sThumbRY = (SHORT)0xFFC0;
    return ERROR_SUCCESS;
}

VOID WINAPI xinput_XInputEnable(BOOL On) { Enabled = On; }

DWORD WINAPI xinput_XInputGetBatteryInformation(DWORD Player, BYTE Type, XINPUT_BATTERY_INFORMATION *B)
{
    UNREFERENCED_PARAMETER(Type);
    if (Player > 3 || !B) return ERROR_BAD_ARGUMENTS;
    if (Slot(Player, JoyCount()) < 0) return ERROR_DEVICE_NOT_CONNECTED_;
    B->BatteryType = 1;                                  /* wired */
    B->BatteryLevel = 3;                                 /* full */
    return ERROR_SUCCESS;
}

DWORD WINAPI xinput_XInputGetKeystroke(DWORD Player, DWORD Reserved, PVOID Keystroke)
{
    UNREFERENCED_PARAMETER(Reserved); UNREFERENCED_PARAMETER(Keystroke);
    if (Player != 0xFF && Player > 3) return ERROR_BAD_ARGUMENTS;
    return JoyCount() ? ERROR_EMPTY_ : ERROR_DEVICE_NOT_CONNECTED_;
}

DWORD WINAPI xinput_XInputGetDSoundAudioDeviceGuids(DWORD Player, PVOID Render, PVOID Capture)
{
    UNREFERENCED_PARAMETER(Render); UNREFERENCED_PARAMETER(Capture);
    if (Player > 3) return ERROR_BAD_ARGUMENTS;
    return ERROR_DEVICE_NOT_CONNECTED_;
}

DWORD WINAPI xinput_XInputGetAudioDeviceIds(DWORD Player, LPWSTR r, UINT *rn, LPWSTR c, UINT *cn)
{
    UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(c);
    if (rn) *rn = 0;
    if (cn) *cn = 0;
    return Player > 3 ? ERROR_BAD_ARGUMENTS : ERROR_DEVICE_NOT_CONNECTED_;
}

/* ================================================================ winmm: joyGetPosEx and friends */
#define JOYERR_PARMS_ 165
#define JOYERR_UNPLUGGED_ 167
typedef struct {
    DWORD dwSize, dwFlags, dwXpos, dwYpos, dwZpos, dwRpos, dwUpos, dwVpos, dwButtons, dwButtonNumber, dwPOV, dwReserved1, dwReserved2;
} JOYINFOEX;
typedef struct { UINT wXpos, wYpos, wZpos, wButtons; } JOYINFO;

static DWORD Unsigned(LONG v) { return (DWORD)(v + 32768); }        /* -32768..32767 -> 0..65535 */

UINT WINAPI winmm_joyGetNumDevs(VOID) { return 16; }               /* as Windows: the slots there could be */

UINT WINAPI winmm_joyGetPosEx(UINT Id, JOYINFOEX *J)
{
    if (!J || Id >= 16) return JOYERR_PARMS_;
    JOY_STATE s;
    if (Id >= JOY_MAX || !JoyGetState(Id, &s)) return JOYERR_UNPLUGGED_;
    J->dwXpos = Unsigned(s.Axis[0]);
    J->dwYpos = Unsigned(s.Axis[1]);
    J->dwZpos = Unsigned(s.Axis[2]);
    J->dwRpos = Unsigned(s.Axis[5]);                    /* rudder: Rz */
    J->dwUpos = Unsigned(s.Axis[3]);
    J->dwVpos = Unsigned(s.Axis[4]);
    J->dwButtons = s.Buttons;
    J->dwButtonNumber = 0;
    for (ULONG b = s.Buttons; b; b &= b - 1) J->dwButtonNumber++;
    J->dwPOV = s.Pov < 0 ? 0xFFFF : (DWORD)s.Pov;
    return 0;
}

UINT WINAPI winmm_joyGetPos(UINT Id, JOYINFO *J)
{
    JOYINFOEX x = { sizeof(x), 0xFF };
    UINT r = winmm_joyGetPosEx(Id, &x);
    if (r) return r;
    if (!J) return JOYERR_PARMS_;
    J->wXpos = x.dwXpos; J->wYpos = x.dwYpos; J->wZpos = x.dwZpos; J->wButtons = x.dwButtons & 15;
    return 0;
}

typedef struct {
    WORD wMid, wPid;
    CHAR szPname[32];
    UINT wXmin, wXmax, wYmin, wYmax, wZmin, wZmax, wNumButtons, wPeriodMin, wPeriodMax, wRmin, wRmax, wUmin, wUmax, wVmin, wVmax, wCaps,
         wMaxAxes, wNumAxes, wMaxButtons;
    CHAR szRegKey[32], szOEMVxD[260];
} JOYCAPSA;
typedef struct {
    WORD wMid, wPid;
    WCHAR szPname[32];
    UINT wXmin, wXmax, wYmin, wYmax, wZmin, wZmax, wNumButtons, wPeriodMin, wPeriodMax, wRmin, wRmax, wUmin, wUmax, wVmin, wVmax, wCaps,
         wMaxAxes, wNumAxes, wMaxButtons;
    WCHAR szRegKey[32], szOEMVxD[260];
} JOYCAPSW;

static UINT Caps(UINT_PTR Id, JOYCAPSA *A, JOYCAPSW *W)
{
    JOY_INFO in;
    if (Id >= JOY_MAX || !JoyGetInfo((ULONG)Id, &in)) return Id >= 16 ? JOYERR_PARMS_ : JOYERR_UNPLUGGED_;
    UINT caps = 0;
    if (in.AxisMask & 4) caps |= 1;                     /* JOYCAPS_HASZ */
    if (in.AxisMask & 32) caps |= 2;                    /* HASR */
    if (in.AxisMask & 8) caps |= 4;                     /* HASU */
    if (in.AxisMask & 16) caps |= 8;                    /* HASV */
    if (in.Pov) caps |= 16 | 64;                        /* HASPOV, POVCTS */
    JOYCAPSA a;
    memset(&a, 0, sizeof(a));
    a.wMid = in.Vid; a.wPid = in.Pid;
    strncpy(a.szPname, in.Name, 31);
    a.wXmax = a.wYmax = a.wZmax = a.wRmax = a.wUmax = a.wVmax = 65535;
    a.wNumButtons = in.Buttons; a.wMaxButtons = 32;
    a.wPeriodMin = 10; a.wPeriodMax = 1000;
    a.wCaps = caps; a.wMaxAxes = 6; a.wNumAxes = MIN((UINT)in.Axes, 6u);
    strcpy(a.szRegKey, "DINPUT.DLL");
    if (A) *A = a;
    if (W) {
        memset(W, 0, sizeof(*W));
        W->wMid = a.wMid; W->wPid = a.wPid;
        W32AtoW(W->szPname, 32, a.szPname, -1);
        memcpy(&W->wXmin, &a.wXmin, (PUCHAR)&a.szRegKey - (PUCHAR)&a.wXmin);
        W32AtoW(W->szRegKey, 32, a.szRegKey, -1);
    }
    return 0;
}
UINT WINAPI winmm_joyGetDevCapsA(UINT_PTR Id, JOYCAPSA *C, UINT n) { return n < sizeof(JOYCAPSA) - 260 - 32 ? JOYERR_PARMS_ : Caps(Id, C, NULL); }
UINT WINAPI winmm_joyGetDevCapsW(UINT_PTR Id, JOYCAPSW *C, UINT n) { UNREFERENCED_PARAMETER(n); return Caps(Id, NULL, C); }
UINT WINAPI winmm_joyGetThreshold(UINT Id, LPUINT t) { if (t) *t = 0; return Id < 16 ? 0 : JOYERR_PARMS_; }
UINT WINAPI winmm_joySetThreshold(UINT Id, UINT t) { UNREFERENCED_PARAMETER(t); return Id < 16 ? 0 : JOYERR_PARMS_; }
UINT WINAPI winmm_joySetCapture(HWND h, UINT Id, UINT p, BOOL c) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(c); return Id < JOY_MAX && JoyGetInfo(Id, &(JOY_INFO){ 0 }) ? 0 : JOYERR_UNPLUGGED_; }
UINT WINAPI winmm_joyReleaseCapture(UINT Id) { UNREFERENCED_PARAMETER(Id); return 0; }
