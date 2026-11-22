/*
 * hal.c - Hardware Abstraction Layer for standard PC/AT compatibles
 *         (8259 PIC, 8254 PIT, MC146818 RTC, PCI mechanism #1, reset/power)
 */
#include "../inc/apex.h"

#define PIC1_CMD    0x20
#define PIC1_DATA   0x21
#define PIC2_CMD    0xA0
#define PIC2_DATA   0xA1

static USHORT HalpIrqMask = 0xFFFB;          /* everything masked except cascade */

static VOID HalpWriteMask(VOID)
{
    WRITE_PORT_UCHAR(PIC1_DATA, (UCHAR)(HalpIrqMask & 0xFF));
    WRITE_PORT_UCHAR(PIC2_DATA, (UCHAR)(HalpIrqMask >> 8));
}

static VOID HalpInitializePic(VOID)
{
    WRITE_PORT_UCHAR(PIC1_CMD, 0x11);        /* ICW1: edge, cascade, ICW4 */
    WRITE_PORT_UCHAR(PIC2_CMD, 0x11);
    WRITE_PORT_UCHAR(PIC1_DATA, PRIMARY_VECTOR_BASE);       /* ICW2: vectors 0x30.. */
    WRITE_PORT_UCHAR(PIC2_DATA, PRIMARY_VECTOR_BASE + 8);   /*       0x38.. */
    WRITE_PORT_UCHAR(PIC1_DATA, 0x04);       /* ICW3: slave on IRQ2 */
    WRITE_PORT_UCHAR(PIC2_DATA, 0x02);
    WRITE_PORT_UCHAR(PIC1_DATA, 0x01);       /* ICW4: 8086 mode */
    WRITE_PORT_UCHAR(PIC2_DATA, 0x01);
    HalpWriteMask();
}

VOID HalEnableSystemInterrupt(ULONG Irq)
{
    ULONG f = KiDisableInterrupts();
    HalpIrqMask &= ~(1u << Irq);
    if (Irq >= 8) HalpIrqMask &= ~(1u << 2);
    HalpWriteMask();
    KiRestoreInterrupts(f);
}

VOID HalDisableSystemInterrupt(ULONG Irq)
{
    ULONG f = KiDisableInterrupts();
    HalpIrqMask |= (1u << Irq);
    HalpWriteMask();
    KiRestoreInterrupts(f);
}

VOID HalEndOfInterrupt(ULONG Irq)
{
    if (Irq >= 8)
        WRITE_PORT_UCHAR(PIC2_CMD, 0x20);
    WRITE_PORT_UCHAR(PIC1_CMD, 0x20);
}

BOOLEAN HalIsSpuriousInterrupt(ULONG Irq)
{
    if (Irq == 7) {
        WRITE_PORT_UCHAR(PIC1_CMD, 0x0B);
        return !(READ_PORT_UCHAR(PIC1_CMD) & 0x80);
    }
    if (Irq == 15) {
        WRITE_PORT_UCHAR(PIC2_CMD, 0x0B);
        if (!(READ_PORT_UCHAR(PIC2_CMD) & 0x80)) {
            WRITE_PORT_UCHAR(PIC1_CMD, 0x20);   /* master still saw IRQ2 */
            return TRUE;
        }
    }
    return FALSE;
}

VOID HalInitializeClock(ULONG HertzRate)
{
    ULONG divisor = 1193182 / HertzRate;
    WRITE_PORT_UCHAR(0x43, 0x34);            /* channel 0, lo/hi, rate generator */
    WRITE_PORT_UCHAR(0x40, divisor & 0xFF);
    WRITE_PORT_UCHAR(0x40, (divisor >> 8) & 0xFF);
}

VOID HalInitSystemPhase0(VOID)
{
    HalpInitializePic();
}

/* ------------------------------------------------------------ stall */
VOID KeStallExecutionProcessor(ULONG Microseconds)
{
    if (KeProcessorInfo.TscPerMs) {
        ULONGLONG end = __rdtsc() + (KeProcessorInfo.TscPerMs * Microseconds) / 1000;
        while (__rdtsc() < end) YieldProcessor();
    } else {
        while (Microseconds--) WRITE_PORT_UCHAR(0x80, 0);   /* ~1 us per ISA cycle */
    }
}

/* ------------------------------------------------------------ RTC */
static UCHAR HalpCmosRead(UCHAR Reg)
{
    WRITE_PORT_UCHAR(0x70, Reg);
    return READ_PORT_UCHAR(0x71);
}

static UCHAR Bcd(UCHAR v) { return (v & 0x0F) + (v >> 4) * 10; }

BOOLEAN HalQueryRealTimeClock(PTIME_FIELDS Time)
{
    UCHAR s, m, h, d, mo, y, c, s2, regb;
    ULONG f = KiDisableInterrupts();
    for (int tries = 0; tries < 5; tries++) {
        int spin = 100000;
        while ((HalpCmosRead(0x0A) & 0x80) && --spin) { }
        s = HalpCmosRead(0x00); m = HalpCmosRead(0x02); h = HalpCmosRead(0x04);
        d = HalpCmosRead(0x07); mo = HalpCmosRead(0x08); y = HalpCmosRead(0x09);
        c = HalpCmosRead(0x32);
        s2 = HalpCmosRead(0x00);
        if (s == s2) break;
    }
    regb = HalpCmosRead(0x0B);
    KiRestoreInterrupts(f);

    BOOLEAN pm = (h & 0x80) != 0;
    h &= 0x7F;
    if (!(regb & 0x04)) {
        s = Bcd(s); m = Bcd(m); h = Bcd(h); d = Bcd(d); mo = Bcd(mo); y = Bcd(y); c = Bcd(c);
    }
    if (!(regb & 0x02)) {                     /* 12-hour mode */
        if (h == 12) h = 0;
        if (pm) h += 12;
    }
    if (c < 19 || c > 21) c = 20;
    Time->Year = (SHORT)(c * 100 + y);
    Time->Month = mo;
    Time->Day = d;
    Time->Hour = h;
    Time->Minute = m;
    Time->Second = s;
    Time->Milliseconds = 0;
    /* Zeller-style weekday, 0 = Sunday */
    int Y = Time->Year, M = mo, D = d;
    if (M < 3) { M += 12; Y--; }
    Time->Weekday = (SHORT)((D + 13 * (M + 1) / 5 + Y + Y / 4 - Y / 100 + Y / 400 + 6) % 7);
    return TRUE;
}

/* ------------------------------------------------------------ PCI */
ULONG HalPciReadConfig(ULONG Bus, ULONG Dev, ULONG Fn, ULONG Offset)
{
    ULONG f = KiDisableInterrupts();
    WRITE_PORT_ULONG(0xCF8, 0x80000000u | (Bus << 16) | (Dev << 11) | (Fn << 8) | (Offset & 0xFC));
    ULONG v = READ_PORT_ULONG(0xCFC);
    KiRestoreInterrupts(f);
    return v;
}

VOID HalPciWriteConfig(ULONG Bus, ULONG Dev, ULONG Fn, ULONG Offset, ULONG Value)
{
    ULONG f = KiDisableInterrupts();
    WRITE_PORT_ULONG(0xCF8, 0x80000000u | (Bus << 16) | (Dev << 11) | (Fn << 8) | (Offset & 0xFC));
    WRITE_PORT_ULONG(0xCFC, Value);
    KiRestoreInterrupts(f);
}

static VOID HalpPciFill(ULONG b, ULONG d, ULONG fn, ULONG id, PPCI_DEVICE_INFO o)
{
    ULONG cls = HalPciReadConfig(b, d, fn, 0x08);
    ULONG hdr = HalPciReadConfig(b, d, fn, 0x0C);
    ULONG irq = HalPciReadConfig(b, d, fn, 0x3C);
    o->Bus = (UCHAR)b; o->Device = (UCHAR)d; o->Function = (UCHAR)fn;
    o->VendorId = id & 0xFFFF;
    o->DeviceId = id >> 16;
    o->RevisionId = cls & 0xFF;
    o->ProgIf = (cls >> 8) & 0xFF;
    o->SubClass = (cls >> 16) & 0xFF;
    o->ClassCode = cls >> 24;
    o->HeaderType = (hdr >> 16) & 0x7F;
    o->InterruptLine = irq & 0xFF;
    o->InterruptPin = (irq >> 8) & 0xFF;
    for (int i = 0; i < 6; i++)
        o->Bar[i] = (o->HeaderType == 0) ? HalPciReadConfig(b, d, fn, 0x10 + i * 4) : 0;
}

ULONG HalPciEnumerate(PPCI_DEVICE_INFO Out, ULONG Max)
{
    ULONG n = 0;
    for (ULONG b = 0; b < 16; b++) {
        for (ULONG d = 0; d < 32; d++) {
            ULONG id = HalPciReadConfig(b, d, 0, 0);
            if ((id & 0xFFFF) == 0xFFFF) continue;
            ULONG hdr = HalPciReadConfig(b, d, 0, 0x0C);
            ULONG fns = (hdr & 0x00800000) ? 8 : 1;
            for (ULONG fn = 0; fn < fns; fn++) {
                if (fn) {
                    id = HalPciReadConfig(b, d, fn, 0);
                    if ((id & 0xFFFF) == 0xFFFF) continue;
                }
                if (Out && n < Max)
                    HalpPciFill(b, d, fn, id, &Out[n]);
                n++;
            }
        }
    }
    return n;
}

BOOLEAN HalPciFindDevice(USHORT Vendor, USHORT Device, PPCI_DEVICE_INFO Out)
{
    for (ULONG b = 0; b < 16; b++)
        for (ULONG d = 0; d < 32; d++)
            for (ULONG fn = 0; fn < 8; fn++) {
                ULONG id = HalPciReadConfig(b, d, fn, 0);
                if ((id & 0xFFFF) == 0xFFFF) { if (fn == 0) break; continue; }
                if ((id & 0xFFFF) == Vendor && (id >> 16) == Device) {
                    HalpPciFill(b, d, fn, id, Out);
                    return TRUE;
                }
                if (fn == 0 && !(HalPciReadConfig(b, d, 0, 0x0C) & 0x00800000)) break;
            }
    return FALSE;
}

VOID HalPciEnableBusMaster(PPCI_DEVICE_INFO Dev)
{
    ULONG cmd = HalPciReadConfig(Dev->Bus, Dev->Device, Dev->Function, 0x04);
    cmd |= 0x0007;                           /* I/O space, memory space, bus master */
    HalPciWriteConfig(Dev->Bus, Dev->Device, Dev->Function, 0x04, cmd);
}

const char *HalPciClassName(UCHAR Class, UCHAR SubClass)
{
    switch (Class) {
    case 0x01:
        if (SubClass == 0x01) return "IDE controller";
        if (SubClass == 0x06) return "SATA controller";
        return "Storage controller";
    case 0x02: return "Network controller";
    case 0x03: return "Display controller";
    case 0x04:
        if (SubClass == 0x01) return "Audio controller";
        if (SubClass == 0x03) return "HD Audio controller";
        return "Multimedia controller";
    case 0x05: return "Memory controller";
    case 0x06:
        if (SubClass == 0x00) return "Host bridge";
        if (SubClass == 0x01) return "ISA bridge";
        if (SubClass == 0x04) return "PCI bridge";
        return "Bridge";
    case 0x08: return "System peripheral";
    case 0x0C:
        if (SubClass == 0x03) return "USB controller";
        return "Serial bus controller";
    default: return "Device";
    }
}

/* ------------------------------------------------------------ reset / power */
VOID HalReturnToFirmware(int Routine)
{
    _disable();
    if (Routine == HalPowerDownRoutine) {
        HalpAcpiPowerOff();
        for (;;) __halt();                   /* no ACPI: caller showed "safe to turn off" */
    }
    /* reboot: pulse the reset line through the keyboard controller */
    for (int i = 0; i < 0x10000; i++)
        if (!(READ_PORT_UCHAR(0x64) & 0x02)) break;
    WRITE_PORT_UCHAR(0x64, 0xFE);
    KeStallExecutionProcessor(50000);
    WRITE_PORT_UCHAR(0xCF9, 0x06);           /* PCI reset control */
    KeStallExecutionProcessor(50000);
    /* last resort: triple fault */
    struct { USHORT limit; ULONG base; } __attribute__((packed)) idt = { 0, 0 };
    __asm__ volatile("lidt %0; int3" :: "m"(idt));
    for (;;) __halt();
}
