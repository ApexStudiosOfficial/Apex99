/*
 * usbhid.c - USB keyboards, mice and game controllers (Milestone 23; game controllers Milestone 38)
 *
 *   - keyboards: in the boot protocol (8-byte reports), turned into the same scan codes the PS/2
 *     keyboard gives, with key repeat, for the keyboard class driver;
 *   - mice, trackballs and tablets: their report descriptor is read, so the buttons, the movement
 *     and the wheel are found wherever the device puts them; tablets (absolute position, like
 *     QEMU's and VirtualBox's USB tablet) move the pointer to where they point;
 *   - joysticks and gamepads (HID usage Joystick or Game Pad): axes, buttons and the hat switch,
 *     for JoyGetState (Game Controllers in Control Panel, winmm's joystick API);
 *   - Xbox 360-style pads (XInput, vendor class 0xFF/0x5D/0x01): their own 20-byte reports, for
 *     JoyGetXInput (XInput for Windows programs) and JoyGetState as well.
 *
 * The HID thread polls the interrupt endpoints every few milliseconds.
 */
#include "usb.h"
#include "../input/inpclass.h"

#define MAX_HID     12
#define MAX_FIELDS  48

enum { HID_KEYBOARD = 1, HID_MOUSE, HID_JOY, HID_XINPUT };

typedef struct _HID_FIELD {
    USHORT Page, Usage;             /* a button's usage is its number */
    USHORT Bit, Size;               /* in the report (after the report id byte) */
    LONG Min, Max;
    UCHAR ReportId;
    BOOLEAN Relative, Signed;
} HID_FIELD;

typedef struct _HID {
    BOOLEAN Used;
    UCHAR Kind;
    PUSB_DEVICE Dev;
    PVOID Pipe;
    UCHAR Interface, Ep;
    USHORT Mps;
    UCHAR Last[64];                 /* the previous report */
    /* keyboards */
    UCHAR RepeatKey;
    ULONGLONG RepeatAt;
    /* report descriptor fields (mice, joysticks) */
    HID_FIELD F[MAX_FIELDS];
    ULONG FieldCount;
    BOOLEAN HasIds, Absolute;
    UCHAR Buttons;
    /* joysticks */
    LONG Slot;
} HID;

static HID Hids[MAX_HID];
static CONNECT_DATA KbdConnect, MouConnect;
static BOOLEAN Started;

/* the game controllers' slots */
typedef struct _JOY {
    BOOLEAN Used;
    JOY_INFO Info;
    JOY_STATE State;
    JOY_XINPUT X;
} JOY;
static JOY Joys[JOY_MAX];

/* ------------------------------------------------------------ keyboards */
/* HID usage (0x04..0x65) -> set 1 scan code; 0x100 marks an E0 key */
static const USHORT UsageToScan[0x66] = {
    0, 0, 0, 0, 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26,          /* 00-0F: a..l */
    0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, 0x02, 0x03, /* 10-1F: m..z, 1, 2 */
    0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, /* 20-2F */
    0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, /* 30-3F: ... F1-F6 */
    0x41, 0x42, 0x43, 0x44, 0x57, 0x58, 0x137, 0x46, 0x45, 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, /* 40-4F */
    0x14B, 0x150, 0x148, 0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C, 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, /* 50-5F: arrows, keypad */
    0x48, 0x49, 0x52, 0x53, 0x56, 0x15D,                                                         /* 60-65 */
};
/* the modifiers, bit 0..7 of byte 0: LCtrl LShift LAlt LWin RCtrl RShift RAlt RWin */
static const USHORT ModScan[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static VOID SendKey(USHORT Scan, BOOLEAN Up)
{
    if (!Scan || !KbdConnect.ClassService) return;
    KEYBOARD_INPUT_DATA k = { 0, (USHORT)(Scan & 0xFF), (USHORT)((Up ? KEY_BREAK : KEY_MAKE) | ((Scan & 0x100) ? KEY_E0 : 0)), 0, 0 };
    if (Scan == 0x45 && !Up && FALSE) k.Flags |= KEY_E1;
    ULONG used;
    KbdConnect.ClassService(KbdConnect.ClassDeviceObject, &k, &k + 1, &used);
}

static VOID SendUsage(UCHAR Usage, BOOLEAN Up)
{
    if (Usage < ARRAYSIZE(UsageToScan)) SendKey(UsageToScan[Usage], Up);
}

static VOID KeyboardReport(HID *h, const UCHAR *r, ULONG n)
{
    if (n < 8 || r[2] == 1) return;                            /* rollover error: keep what was down */
    UCHAR changed = r[0] ^ h->Last[0];
    for (int b = 0; b < 8; b++) if (changed & (1 << b)) SendKey(ModScan[b], !(r[0] & (1 << b)));
    for (int i = 2; i < 8; i++) {                              /* let go */
        UCHAR u = h->Last[i];
        if (u < 4) continue;
        BOOLEAN still = FALSE;
        for (int j = 2; j < 8; j++) if (r[j] == u) still = TRUE;
        if (!still) { SendUsage(u, TRUE); if (h->RepeatKey == u) h->RepeatKey = 0; }
    }
    for (int i = 2; i < 8; i++) {                              /* pressed */
        UCHAR u = r[i];
        if (u < 4) continue;
        BOOLEAN was = FALSE;
        for (int j = 2; j < 8; j++) if (h->Last[j] == u) was = TRUE;
        if (!was) { SendUsage(u, FALSE); h->RepeatKey = u; h->RepeatAt = KeQueryTickCount() + 500; }
    }
    memcpy(h->Last, r, 8);
}

/* key repeat, as the keyboard itself does on PS/2: after half a second, 30 a second */
static VOID KeyboardRepeat(HID *h)
{
    if (!h->RepeatKey || KeQueryTickCount() < h->RepeatAt) return;
    SendUsage(h->RepeatKey, FALSE);
    h->RepeatAt = KeQueryTickCount() + 33;
}

/* ------------------------------------------------------------ report descriptors */
static ULONG Bits(const UCHAR *r, ULONG Length, ULONG Bit, ULONG Size)
{
    ULONG v = 0;
    for (ULONG i = 0; i < Size && i < 32; i++) {
        ULONG b = Bit + i;
        if (b / 8 >= Length) break;
        if (r[b / 8] & (1u << (b % 8))) v |= 1u << i;
    }
    return v;
}

static LONG FieldValue(const HID_FIELD *f, const UCHAR *r, ULONG n)
{
    ULONG v = Bits(r, n, f->Bit, f->Size);
    if (f->Signed && f->Size < 32 && (v & (1u << (f->Size - 1)))) return (LONG)(v | ~((1u << f->Size) - 1));
    return (LONG)v;
}

/* the main items of the descriptor we care about: inputs, with their usages */
static VOID ParseReport(HID *h, const UCHAR *d, ULONG n)
{
    USHORT page = 0, usages[16], umin = 0, umax = 0;
    ULONG nu = 0, size = 0, count = 0;
    LONG lmin = 0, lmax = 0;
    UCHAR id = 0;
    ULONG bit[256];
    memset(bit, 0, sizeof(bit));
    for (ULONG i = 0; i < n;) {
        UCHAR p = d[i];
        if (p == 0xFE) { i += 3 + (i + 1 < n ? d[i + 1] : 0); continue; }   /* a long item */
        ULONG sz = (p & 3) == 3 ? 4 : (p & 3);
        if (i + 1 + sz > n) break;
        ULONG v = 0;
        for (ULONG k = 0; k < sz; k++) v |= (ULONG)d[i + 1 + k] << (8 * k);
        LONG sv = sz == 1 ? (LONG)(CHAR)v : sz == 2 ? (LONG)(SHORT)v : (LONG)v;
        switch (p & 0xFC) {
        case 0x04: page = (USHORT)v; break;                                /* usage page */
        case 0x14: lmin = sv; break;
        case 0x24: lmax = sz == 1 && lmin >= 0 ? (LONG)v : sv; break;
        case 0x74: size = v; break;
        case 0x94: count = v; break;
        case 0x84: id = (UCHAR)v; h->HasIds = TRUE; break;
        case 0x08: if (nu < 16) usages[nu++] = (USHORT)v; break;           /* usage */
        case 0x18: umin = (USHORT)v; break;
        case 0x28: umax = (USHORT)v; break;
        case 0x80: {                                                       /* input */
            BOOLEAN constant = v & 1, variable = (v & 2) != 0, relative = (v & 4) != 0;
            for (ULONG k = 0; k < count; k++) {
                if (!constant && variable && h->FieldCount < MAX_FIELDS) {
                    USHORT u = nu ? usages[MIN(k, nu - 1)] : umin ? (USHORT)(umin + k) : (USHORT)umax;
                    if (umin && umax && !nu) u = (USHORT)MIN((ULONG)umin + k, (ULONG)umax);
                    HID_FIELD *f = &h->F[h->FieldCount++];
                    f->Page = page; f->Usage = u; f->Bit = (USHORT)bit[id]; f->Size = (USHORT)size;
                    f->Min = lmin; f->Max = lmax; f->ReportId = id; f->Relative = relative; f->Signed = lmin < 0;
                }
                bit[id] += size;
            }
            nu = 0; umin = umax = 0;
            break;
        }
        case 0x90: case 0xB0: bit[id] += size * count; nu = 0; umin = umax = 0; break;   /* output, feature: not in input reports */
        case 0xA0: case 0xC0: nu = 0; umin = umax = 0; break;                            /* collections */
        default: break;
        }
        i += 1 + sz;
    }
}

static const HID_FIELD *Find(HID *h, USHORT Page, USHORT Usage)
{
    for (ULONG i = 0; i < h->FieldCount; i++) if (h->F[i].Page == Page && h->F[i].Usage == Usage) return &h->F[i];
    return NULL;
}

/* ------------------------------------------------------------ mice */
static VOID MouseReport(HID *h, const UCHAR *r, ULONG n)
{
    UCHAR id = h->HasIds ? r[0] : 0;
    const UCHAR *body = h->HasIds ? r + 1 : r;
    ULONG len = h->HasIds ? n - 1 : n;
    LONG dx = 0, dy = 0, dz = 0, ax = -1, ay = -1;
    ULONG buttons = 0;
    BOOLEAN any = FALSE;
    for (ULONG i = 0; i < h->FieldCount; i++) {
        HID_FIELD *f = &h->F[i];
        if (f->ReportId != id) continue;
        any = TRUE;
        LONG v = FieldValue(f, body, len);
        if (f->Page == 9 && f->Usage >= 1 && f->Usage <= 5) { if (v) buttons |= 1u << (f->Usage - 1); }
        else if (f->Page == 1 && f->Usage == 0x30) { if (f->Relative) dx = v; else ax = f->Max > f->Min ? (v - f->Min) * 65535 / (f->Max - f->Min) : 0; }
        else if (f->Page == 1 && f->Usage == 0x31) { if (f->Relative) dy = v; else ay = f->Max > f->Min ? (v - f->Min) * 65535 / (f->Max - f->Min) : 0; }
        else if (f->Page == 1 && f->Usage == 0x38) dz = v;
    }
    if (!any || !MouConnect.ClassService) return;
    ULONG changed = buttons ^ h->Buttons;
    h->Buttons = (UCHAR)buttons;
    MOUSE_INPUT_DATA m;
    memset(&m, 0, sizeof(m));
    m.Flags = ax >= 0 ? MOUSE_MOVE_ABSOLUTE : MOUSE_MOVE_RELATIVE;
    if (changed & 1) m.ButtonFlags |= (buttons & 1) ? MOUSE_LEFT_BUTTON_DOWN : MOUSE_LEFT_BUTTON_UP;
    if (changed & 2) m.ButtonFlags |= (buttons & 2) ? MOUSE_RIGHT_BUTTON_DOWN : MOUSE_RIGHT_BUTTON_UP;
    if (changed & 4) m.ButtonFlags |= (buttons & 4) ? MOUSE_MIDDLE_BUTTON_DOWN : MOUSE_MIDDLE_BUTTON_UP;
    if (dz) { m.ButtonFlags |= MOUSE_WHEEL; m.ButtonData = (SHORT)(dz * 120); }
    m.RawButtons = buttons;
    m.LastX = ax >= 0 ? ax : dx;
    m.LastY = ay >= 0 ? ay : dy;
    if (ax < 0 && !m.ButtonFlags && !dx && !dy) return;
    ULONG used;
    MouConnect.ClassService(MouConnect.ClassDeviceObject, &m, &m + 1, &used);
}

/* the boot protocol of mice that don't describe themselves usefully: buttons, x, y */
static VOID BootMouseFields(HID *h)
{
    h->FieldCount = 0;
    for (int b = 0; b < 3; b++) h->F[h->FieldCount++] = (HID_FIELD){ 9, (USHORT)(b + 1), (USHORT)b, 1, 0, 1, 0, FALSE, FALSE };
    h->F[h->FieldCount++] = (HID_FIELD){ 1, 0x30, 8, 8, -127, 127, 0, TRUE, TRUE };
    h->F[h->FieldCount++] = (HID_FIELD){ 1, 0x31, 16, 8, -127, 127, 0, TRUE, TRUE };
}

/* ------------------------------------------------------------ game controllers */
static LONG Scale(const HID_FIELD *f, LONG v)
{
    if (f->Max <= f->Min) return 0;
    LONGLONG s = ((LONGLONG)(v - f->Min) * 65535) / (f->Max - f->Min) - 32768;
    return (LONG)MAX(-32768, MIN(32767, s));
}

static const USHORT JoyAxisUsage[JOY_AXES] = { 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37 };

static VOID JoyReport(HID *h, const UCHAR *r, ULONG n)
{
    UCHAR id = h->HasIds ? r[0] : 0;
    const UCHAR *body = h->HasIds ? r + 1 : r;
    ULONG len = h->HasIds ? n - 1 : n;
    if (h->Slot < 0) return;
    JOY *j = &Joys[h->Slot];
    JOY_STATE s = j->State;
    BOOLEAN any = FALSE;
    for (ULONG i = 0; i < h->FieldCount; i++) {
        HID_FIELD *f = &h->F[i];
        if (f->ReportId != id) continue;
        any = TRUE;
        LONG v = FieldValue(f, body, len);
        if (f->Page == 9 && f->Usage >= 1 && f->Usage <= 32) {
            if (v) s.Buttons |= 1u << (f->Usage - 1); else s.Buttons &= ~(1u << (f->Usage - 1));
        } else if (f->Page == 1 && f->Usage == 0x39) {                    /* the hat: 8 directions, or centred */
            LONG range = f->Max - f->Min + 1;
            s.Pov = v < f->Min || v > f->Max ? -1 : range >= 8 ? (v - f->Min) * 36000 / range : (v - f->Min) * 9000;
        } else if (f->Page == 1) {
            for (int a = 0; a < JOY_AXES; a++) if (f->Usage == JoyAxisUsage[a]) s.Axis[a] = Scale(f, v);
        }
    }
    if (!any) return;
    /* the same in XInput's layout: sticks, triggers from Z/Rz or Rx/Ry, the first buttons as A B X Y */
    JOY_XINPUT x;
    memset(&x, 0, sizeof(x));
    x.LX = (SHORT)s.Axis[0];
    x.LY = (SHORT)MIN(32767, -s.Axis[1] - 1);
    BOOLEAN rIsRx = (j->Info.AxisMask & (1 << 3)) && (j->Info.AxisMask & (1 << 4)) && !(j->Info.AxisMask & (1 << 5));
    x.RX = (SHORT)(rIsRx ? s.Axis[3] : s.Axis[2]);
    x.RY = (SHORT)MIN(32767, -(rIsRx ? s.Axis[4] : s.Axis[5]) - 1);
    static const USHORT map[10] = { 0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0, 0, 0x0020, 0x0010 };   /* A B X Y LB RB LT RT Back Start */
    for (int b = 0; b < 10; b++) if (s.Buttons & (1u << b)) x.Buttons |= map[b];
    if (s.Buttons & (1u << 6)) x.LeftTrigger = 255;
    if (s.Buttons & (1u << 7)) x.RightTrigger = 255;
    if (s.Buttons & (1u << 10)) x.Buttons |= 0x0040;
    if (s.Buttons & (1u << 11)) x.Buttons |= 0x0080;
    if (s.Pov >= 0) {
        LONG p = s.Pov;
        if (p >= 31500 || p <= 4500) x.Buttons |= 0x0001;
        if (p >= 4500 && p <= 13500) x.Buttons |= 0x0008;
        if (p >= 13500 && p <= 22500) x.Buttons |= 0x0002;
        if (p >= 22500 && p <= 31500) x.Buttons |= 0x0004;
    }
    ULONG irql = KiDisableInterrupts();          /* the state is copied whole, never half */
    s.Packet = j->State.Packet + 1;
    x.Packet = s.Packet;
    j->State = s;
    j->X = x;
    KiRestoreInterrupts(irql);
}

/* an Xbox 360-style pad's report: buttons, triggers, two sticks */
static VOID XInputReport(HID *h, const UCHAR *r, ULONG n)
{
    if (h->Slot < 0 || n < 14 || r[0] != 0x00 || r[1] < 0x14) return;   /* not an input report (LEDs, rumble acks) */
    JOY *j = &Joys[h->Slot];
    JOY_XINPUT x;
    x.Buttons = (USHORT)(r[2] | (r[3] << 8));
    x.LeftTrigger = r[4];
    x.RightTrigger = r[5];
    x.LX = (SHORT)(r[6] | (r[7] << 8));
    x.LY = (SHORT)(r[8] | (r[9] << 8));
    x.RX = (SHORT)(r[10] | (r[11] << 8));
    x.RY = (SHORT)(r[12] | (r[13] << 8));
    JOY_STATE s;
    memset(&s, 0, sizeof(s));
    s.Axis[0] = x.LX; s.Axis[1] = -(LONG)x.LY - 1;
    s.Axis[2] = (LONG)x.LeftTrigger * 257 - 32768;
    s.Axis[3] = x.RX; s.Axis[4] = -(LONG)x.RY - 1;
    s.Axis[5] = (LONG)x.RightTrigger * 257 - 32768;
    static const USHORT order[10] = { 0x1000, 0x2000, 0x4000, 0x8000, 0x0100, 0x0200, 0x0020, 0x0010, 0x0040, 0x0080 };
    for (int b = 0; b < 10; b++) if (x.Buttons & order[b]) s.Buttons |= 1u << b;
    BOOLEAN up = x.Buttons & 1, down = x.Buttons & 2, left = x.Buttons & 4, right = x.Buttons & 8;
    s.Pov = up ? (right ? 4500 : left ? 31500 : 0) : down ? (right ? 13500 : left ? 22500 : 18000) : right ? 9000 : left ? 27000 : -1;
    ULONG irql = KiDisableInterrupts();          /* the state is copied whole, never half */
    s.Packet = x.Packet = j->State.Packet + 1;
    j->State = s;
    j->X = x;
    KiRestoreInterrupts(irql);
}

static LONG NewJoy(HID *h)
{
    for (LONG i = 0; i < JOY_MAX; i++) {
        if (Joys[i].Used) continue;
        JOY *j = &Joys[i];
        memset(j, 0, sizeof(*j));
        j->Used = TRUE;
        j->State.Pov = -1;
        JOY_INFO *in = &j->Info;
        strncpy(in->Name, h->Dev->Product[0] ? h->Dev->Product : h->Kind == HID_XINPUT ? "Xbox 360-style controller" : "USB game controller",
                sizeof(in->Name) - 1);
        in->Vid = h->Dev->Vid;
        in->Pid = h->Dev->Pid;
        if (h->Kind == HID_XINPUT) {
            in->XInput = TRUE; in->Axes = 6; in->AxisMask = 0x3F; in->Buttons = 10; in->Pov = 1;
        } else {
            for (ULONG f = 0; f < h->FieldCount; f++) {
                HID_FIELD *x = &h->F[f];
                if (x->Page == 9 && x->Usage <= 32 && x->Usage > in->Buttons) in->Buttons = (UCHAR)x->Usage;
                if (x->Page == 1 && x->Usage == 0x39) in->Pov = 1;
                for (int a = 0; a < JOY_AXES; a++)
                    if (x->Page == 1 && x->Usage == JoyAxisUsage[a] && !(in->AxisMask & (1u << a))) { in->AxisMask |= 1u << a; in->Axes++; }
            }
        }
        DbgPrint("usbhid: game controller %u: %s (%u axes, %u buttons%s%s)\n", i, in->Name, in->Axes, in->Buttons, in->Pov ? ", a hat" : "",
                 in->XInput ? ", XInput" : "");
        return i;
    }
    return -1;
}

ULONG JoyCount(VOID)
{
    ULONG n = 0;
    for (ULONG i = 0; i < JOY_MAX; i++) if (Joys[i].Used) n = i + 1;
    return n;
}

BOOLEAN JoyGetInfo(ULONG Index, PJOY_INFO Info)
{
    if (Index >= JOY_MAX || !Joys[Index].Used) return FALSE;
    *Info = Joys[Index].Info;
    return TRUE;
}

BOOLEAN JoyGetState(ULONG Index, PJOY_STATE State)
{
    if (Index >= JOY_MAX || !Joys[Index].Used) return FALSE;
    ULONG irql = KiDisableInterrupts();          /* the state is copied whole, never half */
    *State = Joys[Index].State;
    KiRestoreInterrupts(irql);
    return TRUE;
}

BOOLEAN JoyGetXInput(ULONG Index, PJOY_XINPUT State)
{
    if (Index >= JOY_MAX || !Joys[Index].Used) return FALSE;
    ULONG irql = KiDisableInterrupts();          /* the state is copied whole, never half */
    *State = Joys[Index].X;
    KiRestoreInterrupts(irql);
    return TRUE;
}

/* ------------------------------------------------------------ the class driver */
/* the interface to use: an XInput pad's, a boot keyboard, then a mouse or a joystick/gamepad */
static PUCHAR FindBootInterface(PUSB_DEVICE Dev, PUCHAR Kind)
{
    PUCHAR i;
    if ((i = UsbFindInterface(Dev, 0xFF, 0x5D, 0x01))) { *Kind = HID_XINPUT; return i; }
    if ((i = UsbFindInterface(Dev, 0x03, 1, 1))) { *Kind = HID_KEYBOARD; return i; }
    if ((i = UsbFindInterface(Dev, 0x03, -1, 2))) { *Kind = HID_MOUSE; return i; }
    if ((i = UsbFindInterface(Dev, 0x03, -1, -1))) { *Kind = 0; return i; }   /* decided by its report descriptor */
    return NULL;
}

static BOOLEAN UsbHidWants(PUSB_DEVICE Dev)
{
    UCHAR kind;
    PUCHAR i = FindBootInterface(Dev, &kind);
    return i && UsbFindEndpoint(Dev, i, 3, TRUE) && Dev->Hc->IntrOpen;
}

static NTSTATUS UsbHidAttach(PUSB_DEVICE Dev)
{
    HID *h = NULL;
    for (ULONG i = 0; i < MAX_HID && !h; i++) if (!Hids[i].Used) h = &Hids[i];
    if (!h) return STATUS_INSUFFICIENT_RESOURCES;
    memset(h, 0, sizeof(*h));
    h->Slot = -1;
    UCHAR kind;
    PUCHAR itf = FindBootInterface(Dev, &kind), ep = UsbFindEndpoint(Dev, itf, 3, TRUE);
    h->Dev = Dev;
    h->Kind = kind;
    h->Interface = itf[2];
    h->Ep = ep[2];
    h->Mps = ep[4] | ((ep[5] & 7) << 8);
    if (kind != HID_XINPUT) {
        UsbRequest(Dev, 0x21, 0x0A /* SET_IDLE */, 0, h->Interface, NULL, 0, NULL);
        if (kind == HID_KEYBOARD) UsbRequest(Dev, 0x21, 0x0B /* SET_PROTOCOL */, 0 /* boot */, h->Interface, NULL, 0, NULL);
        else {
            /* the report descriptor, from the HID descriptor that follows the interface */
            USHORT rlen = 0;
            for (PUCHAR x = itf + itf[0]; x < Dev->Config + Dev->ConfigLength && x[0] >= 2 && x[1] != 4; x += x[0])
                if (x[1] == 0x21 && x[0] >= 9) rlen = x[7] | (x[8] << 8);
            ULONG got = 0;
            if (rlen && NT_SUCCESS(UsbRequest(Dev, 0x81, 6, 0x2200, h->Interface, UsbScratch, MIN(rlen, (USHORT)0x1000), &got)) && got) {
                /* what is it: the first application collection's usage (Generic Desktop 2 mouse, 4 joystick, 5 game pad) */
                for (ULONG k = 0; k + 3 < got && !kind; k++)
                    if (UsbScratch[k] == 0x05 && UsbScratch[k + 1] == 0x01 && UsbScratch[k + 2] == 0x09)
                        kind = UsbScratch[k + 3] == 2 ? HID_MOUSE : (UsbScratch[k + 3] == 4 || UsbScratch[k + 3] == 5) ? HID_JOY : 0;
                ParseReport(h, UsbScratch, got);
            }
            if (kind == HID_MOUSE && !Find(h, 1, 0x30)) {
                UsbRequest(Dev, 0x21, 0x0B, 0 /* boot */, h->Interface, NULL, 0, NULL);
                BootMouseFields(h);
                h->HasIds = FALSE;
            }
            h->Kind = kind;
        }
    }
    if (!h->Kind) { DbgPrint("usbhid: %s isn't a keyboard, mouse or game controller\n", Dev->Product); return STATUS_NOT_SUPPORTED; }
    h->Pipe = Dev->Hc->IntrOpen(Dev->Hc, Dev, h->Ep, h->Mps, ep[6], MIN(h->Mps, (USHORT)64));
    if (!h->Pipe) return STATUS_INSUFFICIENT_RESOURCES;
    if (h->Kind == HID_JOY || h->Kind == HID_XINPUT) h->Slot = NewJoy(h);
    h->Used = TRUE;
    Dev->DriverData = h;
    static PCSTR const kinds[] = { "", "keyboard", "mouse", "game controller", "Xbox 360-style controller" };
    DbgPrint("usbhid: %s: %s (%04x:%04x)\n", kinds[h->Kind], Dev->Product[0] ? Dev->Product : "USB device", Dev->Vid, Dev->Pid);
    return STATUS_SUCCESS;
}

static VOID UsbHidDetach(PUSB_DEVICE Dev)
{
    HID *h = Dev->DriverData;
    if (!h) return;
    if (h->Kind == HID_KEYBOARD) {                             /* let go of whatever was held */
        for (int b = 0; b < 8; b++) if (h->Last[0] & (1 << b)) SendKey(ModScan[b], TRUE);
        for (int i = 2; i < 8; i++) if (h->Last[i] >= 4) SendUsage(h->Last[i], TRUE);
    }
    if (h->Slot >= 0) Joys[h->Slot].Used = FALSE;
    if (h->Pipe) Dev->Hc->IntrClose(Dev->Hc, h->Pipe);
    h->Used = FALSE;
    Dev->DriverData = NULL;
}

const USB_CLASS UsbHidClass = { "HID", UsbHidWants, UsbHidAttach, UsbHidDetach };

static VOID HidThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        BOOLEAN any = FALSE;
        ExAcquireFastMutex(&UsbLock);
        for (ULONG i = 0; i < MAX_HID; i++) {
            HID *h = &Hids[i];
            if (!h->Used || !h->Dev || !h->Dev->Present) continue;
            any = TRUE;
            UCHAR r[64];
            ULONG got = 0;
            NTSTATUS st = h->Dev->Hc->IntrPoll(h->Dev->Hc, h->Pipe, r, &got);
            if (st == STATUS_SUCCESS && got) {
                switch (h->Kind) {
                case HID_KEYBOARD: KeyboardReport(h, r, got); break;
                case HID_MOUSE: MouseReport(h, r, got); break;
                case HID_JOY: JoyReport(h, r, got); break;
                case HID_XINPUT: XInputReport(h, r, got); break;
                }
            } else if (st == STATUS_USB_STALL) UsbClearHalt(h->Dev, h->Ep);
            if (h->Kind == HID_KEYBOARD) KeyboardRepeat(h);
        }
        ExReleaseFastMutex(&UsbLock);
        KeSleepMs(any ? 4 : 50);
    }
}

VOID UsbHidStart(VOID)
{
    if (Started) return;
    Started = TRUE;
    InpConnectToClass(KEYBOARD_CLASS_NAME, &KbdConnect);
    InpConnectToClass(POINTER_CLASS_NAME, &MouConnect);
    PsCreateSystemThread(NULL, HidThread, NULL, 12, "UsbHid");
}
