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

/* Milestone 32: the clock from the local APIC timer, for PCs whose 8254 doesn't tick */
static volatile PULONG HalpLapic;            /* xAPIC registers, or NULL in x2APIC mode */
static BOOLEAN HalpLapicClock, HalpX2Apic;

static ULONGLONG HalpRdMsr(ULONG Msr) { ULONG lo, hi; __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(Msr)); return ((ULONGLONG)hi << 32) | lo; }
static VOID HalpWrMsr(ULONG Msr, ULONGLONG V) { __asm__ volatile("wrmsr" :: "c"(Msr), "a"((ULONG)V), "d"((ULONG)(V >> 32))); }
static ULONG HalpApicRead(ULONG Reg) { return HalpX2Apic ? (ULONG)HalpRdMsr(0x800 + Reg / 16) : HalpLapic[Reg / 4]; }
static VOID HalpApicWrite(ULONG Reg, ULONG V) { if (HalpX2Apic) HalpWrMsr(0x800 + Reg / 16, V); else HalpLapic[Reg / 4] = V; }

VOID HalEndOfInterrupt(ULONG Irq)
{
    if (Irq == 0 && HalpLapicClock) {        /* the tick came from the local APIC, not the PIC */
        HalpApicWrite(0x0B0, 0);
        return;
    }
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

/* is the 8254 counting? Many Intel PCs started through UEFI gate its clock off to save power,
   so it never interrupts, and nothing that waits for the clock would ever go on */
BOOLEAN HalIsPitCounting(VOID)
{
    USHORT c[2];
    for (int i = 0; i < 2; i++) {
        WRITE_PORT_UCHAR(0x43, 0x00);        /* latch channel 0 */
        c[i] = READ_PORT_UCHAR(0x40);
        c[i] |= (USHORT)(READ_PORT_UCHAR(0x40) << 8);
        if (!i) for (int k = 0; k < 2000; k++) WRITE_PORT_UCHAR(0x80, 0);   /* a millisecond or more */
    }
    return c[0] != c[1];
}

static UCHAR HalpCmosRead(UCHAR Reg);
static VOID HalpCmosWrite(UCHAR Reg, UCHAR Value);

/* the TSC's rate, without the 8254: CPUID leaf 0x15 when it names the crystal, else the time
   between two ticks of the RTC's seconds (up to two seconds, only on PCs that need it) */
ULONGLONG HalEstimateTscHz(VOID)
{
    ULONG r[4];
    __cpuid(r, 0);
    if (r[0] >= 0x15) {
        __cpuid(r, 0x15);
        if (r[0] && r[1] && r[2]) return (ULONGLONG)r[2] * r[1] / r[0];
    }
    UCHAR s0 = HalpCmosRead(0);
    ULONGLONG c0 = 0, c1 = 0;
    for (ULONG n = 0; n < 20000000; n++)
        if (HalpCmosRead(0) != s0) { c0 = __rdtsc(); s0 = HalpCmosRead(0); break; }
    for (ULONG n = 0; c0 && n < 20000000; n++)
        if (HalpCmosRead(0) != s0) { c1 = __rdtsc(); break; }
    if (c1 > c0) return c1 - c0;
    __cpuid(r, 0);
    if (r[0] >= 0x16) { __cpuid(r, 0x16); if (r[0]) return (ULONGLONG)r[0] * 1000000; }
    return 2000000000ull;                    /* a guess: 2 GHz */
}

/* run the clock (IRQ 0's vector, HertzRate a second) from the boot processor's local APIC timer */
BOOLEAN HalStartLapicClock(ULONG HertzRate, ULONGLONG TscPerMs)
{
    ULONG r[4];
    __cpuid(r, 1);
    if (!(r[3] & (1 << 9)) || !TscPerMs) return FALSE;
    ULONGLONG base = HalpRdMsr(0x1B);
    if (!(base & 0x800)) HalpWrMsr(0x1B, base |= 0x800);         /* globally enabled */
    HalpX2Apic = (base & 0x400) != 0;
    if (!HalpX2Apic) {
        HalpLapic = MmMapIoSpace(base & 0xFFFFF000u, PAGE_SIZE, MmNonCached);
        if (!HalpLapic) return FALSE;
    }
    ULONG f = KiDisableInterrupts();
    HalpApicWrite(0x080, 0);                                       /* TPR: everything */
    HalpApicWrite(0x0F0, 0x100 | 0xFF);                           /* enabled, spurious vector 0xFF */
    if (HalpApicRead(0x350) & 0x10000) HalpApicWrite(0x350, 0x700);   /* LINT0: the PIC (ExtINT) */
    if (HalpApicRead(0x360) & 0x10000) HalpApicWrite(0x360, 0x400);   /* LINT1: NMI */
    HalpApicWrite(0x3E0, 0x3);                                     /* divide by 16 */
    HalpApicWrite(0x320, 0x10000 | PRIMARY_VECTOR_BASE);           /* masked while measuring */
    HalpApicWrite(0x380, 0xFFFFFFFF);
    ULONG c0 = HalpApicRead(0x390);
    ULONGLONG end = __rdtsc() + TscPerMs * 10;
    while (__rdtsc() < end) YieldProcessor();
    ULONG perMs = (c0 - HalpApicRead(0x390)) / 10;
    if (!perMs) { KiRestoreInterrupts(f); return FALSE; }
    HalpIrqMask |= 1;                                              /* not the 8254's IRQ 0 any more */
    HalpWriteMask();
    HalpLapicClock = TRUE;
    HalpApicWrite(0x320, 0x20000 | PRIMARY_VECTOR_BASE);           /* periodic */
    HalpApicWrite(0x380, perMs * 1000 / HertzRate);
    KiRestoreInterrupts(f);
    DbgPrint("Hal: no clock from the 8254: the clock is the local APIC timer (%u counts a ms%s)\n",
             perMs, HalpX2Apic ? ", x2APIC" : "");
    return TRUE;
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

static VOID HalpCmosWrite(UCHAR Reg, UCHAR Value)
{
    WRITE_PORT_UCHAR(0x70, Reg);
    WRITE_PORT_UCHAR(0x71, Value);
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

/* set the clock (Milestone 35+: internet time and daylight saving). Keeps the clock's own BCD/12-hour format. */
static UCHAR ToBcd(UCHAR v) { return (UCHAR)(((v / 10) << 4) | (v % 10)); }

BOOLEAN HalSetRealTimeClock(PTIME_FIELDS Time)
{
    if (Time->Year < 1980 || Time->Year > 2199 || Time->Month < 1 || Time->Month > 12 || Time->Day < 1 || Time->Day > 31 ||
        Time->Hour > 23 || Time->Minute > 59 || Time->Second > 59)
        return FALSE;
    ULONG f = KiDisableInterrupts();
    UCHAR regb = HalpCmosRead(0x0B);
    BOOLEAN bin = (regb & 0x04) != 0, h24 = (regb & 0x02) != 0;
    UCHAR h = (UCHAR)Time->Hour, pm = 0;
    if (!h24) { pm = h >= 12 ? 0x80 : 0; h = h % 12; if (!h) h = 12; }
    #define V(x) (bin ? (UCHAR)(x) : ToBcd((UCHAR)(x)))
    HalpCmosWrite(0x0B, regb | 0x80);                 /* SET: the clock stops while it's written */
    HalpCmosWrite(0x00, V(Time->Second));
    HalpCmosWrite(0x02, V(Time->Minute));
    HalpCmosWrite(0x04, V(h) | pm);
    HalpCmosWrite(0x07, V(Time->Day));
    HalpCmosWrite(0x08, V(Time->Month));
    HalpCmosWrite(0x09, V(Time->Year % 100));
    HalpCmosWrite(0x32, V(Time->Year / 100));
    HalpCmosWrite(0x0B, regb & ~0x80);
    #undef V
    KiRestoreInterrupts(f);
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
    HalpAcpiReset();                         /* the FADT's reset register first: what real PCs want */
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
