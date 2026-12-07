/*
 * i8042prt.c - 8042 keyboard controller port driver (PS/2 keyboard + mouse)
 */
#include "inpclass.h"

#define I8042_DATA      0x60
#define I8042_STATUS    0x64
#define I8042_COMMAND   0x64
#define STATUS_OBF      0x01
#define STATUS_IBF      0x02
#define STATUS_AUXDATA  0x20

typedef struct _I8042_STATE {
    CONNECT_DATA Keyboard;
    CONNECT_DATA Mouse;
    BOOLEAN MousePresent;
    BOOLEAN HasWheel;
    UCHAR PacketSize;
    UCHAR Packet[4];
    UCHAR PacketIndex;
    UCHAR LastButtons;
    BOOLEAN KbdE0, KbdE1;
    UCHAR KbdE1Skip;
    PKINTERRUPT KbdInterrupt, MouseInterrupt;
    PDEVICE_OBJECT Device;
} I8042_STATE;

static I8042_STATE I8042;

static BOOLEAN I8042WaitWrite(VOID)
{
    for (int i = 0; i < 100000; i++)
        if (!(READ_PORT_UCHAR(I8042_STATUS) & STATUS_IBF)) return TRUE;
    return FALSE;
}

static BOOLEAN I8042WaitRead(VOID)
{
    for (int i = 0; i < 200000; i++) {
        if (READ_PORT_UCHAR(I8042_STATUS) & STATUS_OBF) return TRUE;
        if ((i & 0xFF) == 0xFF) KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static VOID I8042Command(UCHAR Cmd)
{
    I8042WaitWrite();
    WRITE_PORT_UCHAR(I8042_COMMAND, Cmd);
}

static VOID I8042WriteData(UCHAR Data)
{
    I8042WaitWrite();
    WRITE_PORT_UCHAR(I8042_DATA, Data);
}

static int I8042ReadData(VOID)
{
    if (!I8042WaitRead()) return -1;
    return READ_PORT_UCHAR(I8042_DATA);
}

static VOID I8042Flush(VOID)
{
    for (int i = 0; i < 64 && (READ_PORT_UCHAR(I8042_STATUS) & STATUS_OBF); i++) {
        (void)READ_PORT_UCHAR(I8042_DATA);
        KeStallExecutionProcessor(50);
    }
}

static int I8042KbdSend(UCHAR b)
{
    for (int tries = 0; tries < 3; tries++) {
        I8042WriteData(b);
        int r = I8042ReadData();
        if (r == 0xFA) return 0xFA;
        if (r != 0xFE) return r;
    }
    return -1;
}

static int I8042MouseSend(UCHAR b)
{
    for (int tries = 0; tries < 3; tries++) {
        I8042Command(0xD4);
        I8042WriteData(b);
        int r = I8042ReadData();
        if (r == 0xFA) return 0xFA;
        if (r != 0xFE) return r;
    }
    return -1;
}

/* Apex99's Keyboard settings: the repeat delay (0..3: 250 to 1000 ms) and rate (0 slow, 31 fast) */
VOID I8042SetTypematic(ULONG Delay, ULONG Rate)
{
    if (READ_PORT_UCHAR(I8042_STATUS) == 0xFF) return;
    ULONG f = KiDisableInterrupts();
    if (I8042KbdSend(0xF3) == 0xFA) I8042KbdSend((UCHAR)(((Delay & 3) << 5) | (31 - (Rate & 31))));
    I8042Flush();
    KiRestoreInterrupts(f);
}

/* ------------------------------------------------------------ ISRs */
static VOID I8042KeyboardByte(UCHAR b)
{
    if (b == 0xFA || b == 0xFE || b == 0x00 || b == 0xFF) return;       /* acks, errors (0xAA is also Left Shift up) */
    if (I8042.KbdE1Skip) { I8042.KbdE1Skip--; return; }
    if (b == 0xE0) { I8042.KbdE0 = TRUE; return; }
    if (b == 0xE1) {                     /* Pause: E1 1D 45 E1 9D C5 */
        I8042.KbdE1Skip = 5;
        KEYBOARD_INPUT_DATA k = { 0, 0x45, KEY_E1, 0, 0 };
        ULONG used;
        if (I8042.Keyboard.ClassService)
            I8042.Keyboard.ClassService(I8042.Keyboard.ClassDeviceObject, &k, &k + 1, &used);
        return;
    }
    KEYBOARD_INPUT_DATA k;
    k.UnitId = 0;
    k.MakeCode = b & 0x7F;
    k.Flags = ((b & 0x80) ? KEY_BREAK : KEY_MAKE) | (I8042.KbdE0 ? KEY_E0 : 0);
    k.Reserved = 0;
    k.ExtraInformation = 0;
    I8042.KbdE0 = FALSE;
    if (k.MakeCode == 0x2A && (k.Flags & KEY_E0)) return;        /* fake shifts around E0 keys */
    if (k.MakeCode == 0x36 && (k.Flags & KEY_E0)) return;
    ULONG used;
    if (I8042.Keyboard.ClassService)
        I8042.Keyboard.ClassService(I8042.Keyboard.ClassDeviceObject, &k, &k + 1, &used);
}

static BOOLEAN I8042KeyboardIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt); UNREFERENCED_PARAMETER(Context);
    UCHAR status = READ_PORT_UCHAR(I8042_STATUS);
    if (!(status & STATUS_OBF) || (status & STATUS_AUXDATA))
        return FALSE;
    /* take every keyboard byte that is already waiting, not just one: virtual controllers
       (and fast typing or pasted text) can queue several between interrupts */
    for (int n = 0; n < 32; n++) {
        I8042KeyboardByte(READ_PORT_UCHAR(I8042_DATA));
        status = READ_PORT_UCHAR(I8042_STATUS);
        if (!(status & STATUS_OBF) || (status & STATUS_AUXDATA)) break;
    }
    return TRUE;
}

static VOID I8042ProcessMousePacket(VOID)
{
    UCHAR *p = I8042.Packet;
    if (p[0] & 0xC0) return;                     /* overflow: discard */
    LONG dx = (LONG)p[1] - ((p[0] << 4) & 0x100);
    LONG dy = (LONG)p[2] - ((p[0] << 3) & 0x100);
    LONG dz = 0;
    if (I8042.PacketSize == 4) {
        dz = p[3] & 0x0F;
        if (dz & 0x08) dz -= 16;
    }
    UCHAR buttons = p[0] & 0x07;
    UCHAR changed = buttons ^ I8042.LastButtons;
    I8042.LastButtons = buttons;

    MOUSE_INPUT_DATA m;
    memset(&m, 0, sizeof(m));
    m.Flags = MOUSE_MOVE_RELATIVE;
    if (changed & 1) m.ButtonFlags |= (buttons & 1) ? MOUSE_LEFT_BUTTON_DOWN : MOUSE_LEFT_BUTTON_UP;
    if (changed & 2) m.ButtonFlags |= (buttons & 2) ? MOUSE_RIGHT_BUTTON_DOWN : MOUSE_RIGHT_BUTTON_UP;
    if (changed & 4) m.ButtonFlags |= (buttons & 4) ? MOUSE_MIDDLE_BUTTON_DOWN : MOUSE_MIDDLE_BUTTON_UP;
    if (dz) { m.ButtonFlags |= MOUSE_WHEEL; m.ButtonData = (SHORT)(-dz * 120); }
    m.RawButtons = buttons;
    m.LastX = dx;
    m.LastY = -dy;                               /* PS/2 is "up positive" */
    if (!m.ButtonFlags && !dx && !dy) return;
    ULONG used;
    if (I8042.Mouse.ClassService)
        I8042.Mouse.ClassService(I8042.Mouse.ClassDeviceObject, &m, &m + 1, &used);
}

static BOOLEAN I8042MouseIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt); UNREFERENCED_PARAMETER(Context);
    UCHAR status = READ_PORT_UCHAR(I8042_STATUS);
    if (!(status & STATUS_OBF))
        return FALSE;
    UCHAR b = READ_PORT_UCHAR(I8042_DATA);
    if (!(status & STATUS_AUXDATA))
        return TRUE;                             /* stray keyboard byte */
    if (I8042.PacketIndex == 0 && !(b & 0x08))
        return TRUE;                             /* resync: first byte always has bit 3 */
    I8042.Packet[I8042.PacketIndex++] = b;
    if (I8042.PacketIndex >= I8042.PacketSize) {
        I8042.PacketIndex = 0;
        I8042ProcessMousePacket();
    }
    return TRUE;
}

/* ------------------------------------------------------------ init */
static BOOLEAN I8042InitMouse(VOID)
{
    I8042Flush();
    if (I8042MouseSend(0xF6) != 0xFA) return FALSE;          /* set defaults */
    /* IntelliMouse detection: sample rates 200, 100, 80 then read ID */
    UCHAR seq[] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++) {
        I8042MouseSend(0xF3);
        I8042MouseSend(seq[i]);
    }
    int id = -1;
    if (I8042MouseSend(0xF2) == 0xFA)
        id = I8042ReadData();
    I8042.HasWheel = (id == 3 || id == 4);
    I8042.PacketSize = I8042.HasWheel ? 4 : 3;
    I8042MouseSend(0xF3);
    I8042MouseSend(100);                                      /* 100 samples/s */
    I8042MouseSend(0xE8);
    I8042MouseSend(0x02);                                     /* 4 counts/mm */
    return I8042MouseSend(0xF4) == 0xFA;                      /* enable streaming */
}

NTSTATUS I8042DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    if (READ_PORT_UCHAR(I8042_STATUS) == 0xFF) {
        DbgPrint("i8042prt: no controller\n");
        return STATUS_NO_SUCH_DEVICE;
    }
    memset(&I8042, 0, sizeof(I8042));

    I8042Command(0xAD);                         /* disable keyboard port */
    I8042Command(0xA7);                         /* disable aux port */
    I8042Flush();

    I8042Command(0x20);
    int cfg = I8042ReadData();
    if (cfg < 0) cfg = 0x45;
    cfg &= ~0x03;                               /* no IRQs while we set up */
    cfg |= 0x40;                                /* keep scan code translation (set 1) */
    I8042Command(0x60);
    I8042WriteData((UCHAR)cfg);

    I8042Command(0xAE);                         /* enable keyboard port */
    I8042Command(0xA8);                         /* enable aux port */
    I8042Flush();

    I8042KbdSend(0xED);                         /* LEDs off */
    I8042KbdSend(0x00);
    I8042KbdSend(0xF4);                         /* enable scanning */
    I8042.MousePresent = I8042InitMouse();
    I8042Flush();

    NTSTATUS st = InpConnectToClass(KEYBOARD_CLASS_NAME, &I8042.Keyboard);
    if (!NT_SUCCESS(st)) DbgPrint("i8042prt: kbdclass connect failed %08x\n", st);
    if (I8042.MousePresent) {
        st = InpConnectToClass(POINTER_CLASS_NAME, &I8042.Mouse);
        if (NT_SUCCESS(st)) {
            APX_MOUSE_ATTRIBUTES a;
            memset(&a, 0, sizeof(a));
            a.Buttons = 3;
            a.HasWheel = I8042.HasWheel;
            strcpy(a.PortName, I8042.HasWheel ? "PS/2 wheel mouse" : "PS/2 mouse");
            IoSyncDeviceControl(I8042.Mouse.ClassDeviceObject, IOCTL_INTERNAL_MOUSE_SET_ATTRIBUTES,
                                &a, sizeof(a), NULL, 0, NULL);
        }
    }

    IoCreateDevice(Drv, 0, L"\\Device\\KeyboardPort0", FILE_DEVICE_KEYBOARD, 0, FALSE, &I8042.Device);
    if (I8042.Device) strcpy(I8042.Device->Description, "PS/2 keyboard port");
    if (I8042.MousePresent) {
        PDEVICE_OBJECT m;
        if (NT_SUCCESS(IoCreateDevice(Drv, 0, L"\\Device\\PointerPort0", FILE_DEVICE_MOUSE, 0, FALSE, &m)))
            strcpy(m->Description, I8042.HasWheel ? "PS/2 wheel mouse port" : "PS/2 mouse port");
    }

    IoConnectInterrupt(&I8042.KbdInterrupt, I8042KeyboardIsr, NULL, 1);
    if (I8042.MousePresent)
        IoConnectInterrupt(&I8042.MouseInterrupt, I8042MouseIsr, NULL, 12);

    ULONG f = KiDisableInterrupts();
    I8042Command(0x20);
    cfg = I8042ReadData();
    if (cfg < 0) cfg = 0x45;
    cfg |= 0x01 | (I8042.MousePresent ? 0x02 : 0);
    cfg &= ~0x30;                               /* clocks enabled */
    I8042Command(0x60);
    I8042WriteData((UCHAR)cfg);
    I8042Flush();
    KiRestoreInterrupts(f);

    DbgPrint("i8042prt: keyboard ready, mouse %s%s\n", I8042.MousePresent ? "ready" : "absent",
             I8042.HasWheel ? " (wheel)" : "");
    return STATUS_SUCCESS;
}
