/*
 * acpimgr.c - ACPI with ACPICA's AML interpreter (Milestone 35).
 *
 * Until now ApexOS read a few fixed things from the tables and ran none of the firmware's code
 * (kernel/hal/acpi.c), so it couldn't answer the firmware's events: no battery, lid or temperature,
 * and on a laptop the events had to be switched off or they'd storm. Now ACPICA (ext/acpica) runs
 * the firmware's AML, and this file uses it:
 *   - the embedded controller (EC): the small chip a laptop keeps its battery, AC, lid, fan and
 *     temperatures in; ApexOS reads and writes it for the AML and answers its events (_Qxx)
 *   - the power and sleep buttons (fixed and control-method ones) and the lid
 *   - the batteries (_BIF/_BIX, _BST), the AC adapter (_PSR) and the thermal zones (_TMP, _CRT)
 *   - power off and restart the firmware's way (_PTS, then S5; the reset register)
 * It starts as a driver (\Driver\ACPI); "/NOACPI" at the boot menu leaves it out, and if anything in
 * it fails ApexOS carries on with the HAL's fixed-table ACPI as before.
 */
#include "acpi.h"
#include "accommon.h"
#include "apxacpi.h"

#define _COMPONENT ACPI_OS_SERVICES
ACPI_MODULE_NAME("acpimgr")

static int Running;
static char Describe[256];

/* ================================================================ the embedded controller */
static struct {
    int Present;
    unsigned long Data, Cmd;        /* usually 0x62 and 0x66 */
    UINT32 Gpe;
    int HasGpe;
    ACPI_HANDLE Device;
    void *Lock;                     /* one transaction at a time */
    volatile int QueryQueued;
} Ec;

#define EC_OBF 0x01
#define EC_IBF 0x02
#define EC_SCI_EVT 0x20

static int EcWait(int ForOutput)
{
    for (int i = 0; i < 20000; i++) {
        unsigned long s = ApxInPort(Ec.Cmd, 8);
        if (ForOutput ? (s & EC_OBF) : !(s & EC_IBF)) return 0;
        ApxStallUs(10);
    }
    return -1;
}

static ACPI_STATUS EcRead(UINT8 Addr, UINT8 *Out)
{
    if (EcWait(0)) return AE_TIME;
    ApxOutPort(Ec.Cmd, 0x80, 8);
    if (EcWait(0)) return AE_TIME;
    ApxOutPort(Ec.Data, Addr, 8);
    if (EcWait(1)) return AE_TIME;
    *Out = (UINT8)ApxInPort(Ec.Data, 8);
    return AE_OK;
}

static ACPI_STATUS EcWrite(UINT8 Addr, UINT8 Value)
{
    if (EcWait(0)) return AE_TIME;
    ApxOutPort(Ec.Cmd, 0x81, 8);
    if (EcWait(0)) return AE_TIME;
    ApxOutPort(Ec.Data, Addr, 8);
    if (EcWait(0)) return AE_TIME;
    ApxOutPort(Ec.Data, Value, 8);
    return EcWait(0) ? AE_TIME : AE_OK;
}

/* the AML reads and writes the EC's 256 bytes through this */
static ACPI_STATUS EcSpace(UINT32 Function, ACPI_PHYSICAL_ADDRESS Address, UINT32 BitWidth, UINT64 *Value, void *HandlerContext, void *RegionContext)
{
    if (Address > 0xFF || !Value || BitWidth > 64 || (BitWidth & 7)) return AE_BAD_PARAMETER;
    ApxSemWait(Ec.Lock, 1, 0xFFFF);
    ACPI_STATUS st = AE_OK;
    if (Function == ACPI_READ) *Value = 0;
    for (UINT32 i = 0; i < BitWidth / 8 && ACPI_SUCCESS(st); i++) {
        if (Function == ACPI_READ) {
            UINT8 b = 0;
            st = EcRead((UINT8)(Address + i), &b);
            *Value |= (UINT64)b << (i * 8);
        } else st = EcWrite((UINT8)(Address + i), (UINT8)(*Value >> (i * 8)));
    }
    ApxSemSignal(Ec.Lock, 1);
    return st;
}

static ACPI_STATUS EcSetup(ACPI_HANDLE RegionHandle, UINT32 Function, void *HandlerContext, void **RegionContext)
{
    *RegionContext = Function == ACPI_REGION_DEACTIVATE ? NULL : HandlerContext;
    return AE_OK;
}

/* an EC event: ask which (QR_EC), and run its _Qxx method */
static void EcQueries(void *Ctx)
{
    for (int n = 0; n < 32; n++) {
        if (!(ApxInPort(Ec.Cmd, 8) & EC_SCI_EVT)) break;
        UINT8 q = 0;
        ApxSemWait(Ec.Lock, 1, 0xFFFF);
        if (!EcWait(0)) {
            ApxOutPort(Ec.Cmd, 0x84, 8);
            if (!EcWait(1)) q = (UINT8)ApxInPort(Ec.Data, 8);
        }
        ApxSemSignal(Ec.Lock, 1);
        if (!q) break;
        char name[5];
        static const char hex[] = "0123456789ABCDEF";
        name[0] = '_'; name[1] = 'Q'; name[2] = hex[q >> 4]; name[3] = hex[q & 15]; name[4] = 0;
        ACPI_STATUS st = AcpiEvaluateObject(Ec.Device, name, NULL, NULL);
        if (ACPI_FAILURE(st) && st != AE_NOT_FOUND) AcpiOsPrintf("EC: %s failed (%s)\n", name, AcpiFormatException(st));
    }
    Ec.QueryQueued = 0;
    if (Ec.HasGpe) AcpiFinishGpe(NULL, Ec.Gpe);
}

static UINT32 EcGpe(ACPI_HANDLE GpeDevice, UINT32 GpeNumber, void *Context)
{
    if (!Ec.QueryQueued) {
        Ec.QueryQueued = 1;
        if (ACPI_FAILURE(AcpiOsExecute(OSL_GPE_HANDLER, EcQueries, NULL))) { Ec.QueryQueued = 0; return ACPI_INTERRUPT_HANDLED | ACPI_REENABLE_GPE; }
        return ACPI_INTERRUPT_HANDLED;          /* EcQueries finishes the GPE */
    }
    return ACPI_INTERRUPT_HANDLED | ACPI_REENABLE_GPE;
}

static ACPI_STATUS EcCrs(ACPI_RESOURCE *Res, void *Ctx)
{
    int *n = Ctx;
    unsigned long port = 0;
    if (Res->Type == ACPI_RESOURCE_TYPE_IO) port = Res->Data.Io.Minimum;
    else if (Res->Type == ACPI_RESOURCE_TYPE_FIXED_IO) port = Res->Data.FixedIo.Address;
    else return AE_OK;
    if (*n == 0) Ec.Data = port; else if (*n == 1) Ec.Cmd = port;
    (*n)++;
    return AE_OK;
}

static ACPI_STATUS EcFound(ACPI_HANDLE Obj, UINT32 Level, void *Ctx, void **Ret)
{
    if (Ec.Device) return AE_OK;
    int n = 0;
    if (ACPI_FAILURE(AcpiWalkResources(Obj, (char *)METHOD_NAME__CRS, EcCrs, &n)) || n < 2) return AE_OK;
    Ec.Device = Obj;
    return AE_CTRL_TERMINATE;
}

static void EcStart(void)
{
    /* the ECDT: the EC's ports before the namespace is up (what some firmware needs for _INI) */
    ACPI_TABLE_HEADER *t = NULL;
    if (ACPI_SUCCESS(AcpiGetTable((char *)ACPI_SIG_ECDT, 1, &t)) && t) {
        ACPI_TABLE_ECDT *e = (ACPI_TABLE_ECDT *)t;
        if (e->Control.Address && e->Data.Address) {
            Ec.Cmd = (unsigned long)e->Control.Address;
            Ec.Data = (unsigned long)e->Data.Address;
            Ec.Gpe = e->Gpe;
            Ec.HasGpe = 1;
            AcpiGetHandle(NULL, (char *)e->Id, &Ec.Device);
        }
    }
    if (!Ec.Device) AcpiGetDevices((char *)"PNP0C09", EcFound, NULL, NULL);
    if (!Ec.Device || !Ec.Cmd) return;
    if (!Ec.HasGpe) {
        UINT64 g;
        if (ACPI_SUCCESS(AcpiUtEvaluateNumericObject((char *)"_GPE", AcpiNsValidateHandle(Ec.Device), &g))) { Ec.Gpe = (UINT32)g; Ec.HasGpe = 1; }
    }
    Ec.Lock = ApxSemCreate(1, 1);
    ACPI_STATUS st = AcpiInstallAddressSpaceHandler(Ec.Device, ACPI_ADR_SPACE_EC, EcSpace, EcSetup, NULL);
    if (ACPI_FAILURE(st)) { AcpiOsPrintf("EC: no handler (%s)\n", AcpiFormatException(st)); return; }
    Ec.Present = 1;
    AcpiOsPrintf("embedded controller at ports %lx/%lx, GPE %s%x\n", Ec.Data, Ec.Cmd, Ec.HasGpe ? "" : "none ", Ec.Gpe);
}

static void EcEnableEvents(void)
{
    if (!Ec.Present || !Ec.HasGpe) return;
    if (ACPI_SUCCESS(AcpiInstallGpeHandler(NULL, Ec.Gpe, ACPI_GPE_EDGE_TRIGGERED, EcGpe, NULL))) AcpiEnableGpe(NULL, Ec.Gpe);
}

/* ================================================================ batteries, AC, lid, thermal zones */
#define MAX_DEV 8
static ACPI_HANDLE Batteries[MAX_DEV], Adapters[MAX_DEV], Lids[MAX_DEV], Zones[MAX_DEV];
static int NBat, NAc, NLid, NZone;
static APX_POWER_STATUS Status;
static void *StatusLock;
static volatile int RefreshQueued;

static ACPI_STATUS Collect(ACPI_HANDLE Obj, UINT32 Level, void *Ctx, void **Ret)
{
    int kind = (int)(ACPI_SIZE)Ctx;
    ACPI_HANDLE *list = kind == 0 ? Batteries : kind == 1 ? Adapters : kind == 2 ? Lids : Zones;
    int *n = kind == 0 ? &NBat : kind == 1 ? &NAc : kind == 2 ? &NLid : &NZone;
    if (*n < MAX_DEV) list[(*n)++] = Obj;
    return AE_OK;
}

static ACPI_STATUS CollectZone(ACPI_HANDLE Obj, UINT32 Level, void *Ctx, void **Ret)
{
    return Collect(Obj, Level, (void *)3, Ret);
}

static int Integer(ACPI_HANDLE Dev, const char *Method, UINT64 *Out)
{
    ACPI_OBJECT o;
    ACPI_BUFFER b = { sizeof(o), &o };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(Dev, (char *)Method, NULL, &b, ACPI_TYPE_INTEGER))) return 0;
    *Out = o.Integer.Value;
    return 1;
}

static UINT64 PkgInt(ACPI_OBJECT *P, UINT32 I) { return I < P->Package.Count && P->Package.Elements[I].Type == ACPI_TYPE_INTEGER ? P->Package.Elements[I].Integer.Value : 0xFFFFFFFF; }

static void PkgStr(ACPI_OBJECT *P, UINT32 I, char *Out, int Size)
{
    Out[0] = 0;
    if (I >= P->Package.Count) return;
    ACPI_OBJECT *e = &P->Package.Elements[I];
    if (e->Type == ACPI_TYPE_STRING) { strncpy(Out, e->String.Pointer, Size - 1); Out[Size - 1] = 0; }
    else if (e->Type == ACPI_TYPE_BUFFER) {
        int n = e->Buffer.Length < (UINT32)Size - 1 ? (int)e->Buffer.Length : Size - 1;
        memcpy(Out, e->Buffer.Pointer, n);
        Out[n] = 0;
    }
    for (char *p = Out + strlen(Out); p > Out && (p[-1] == ' ' || p[-1] < 0x20); p--) p[-1] = 0;
}

static void Refresh(void *Ctx)
{
    APX_POWER_STATUS s;
    memset(&s, 0, sizeof(s));
    s.Percent = -1;
    s.OnAc = -1;
    s.MinutesLeft = -1;
    s.LidOpen = -1;
    s.TempTenthsC = -1;
    s.CriticalTenthsC = -1;
    unsigned long long now = 0, full = 0, rate = 0, design = 0;
    for (int i = 0; i < NBat; i++) {
        UINT64 sta = 0x1F;
        if (Integer(Batteries[i], "_STA", &sta) && !(sta & 0x10)) continue;      /* not present */
        s.Batteries++;
        /* what it is: _BIX (ACPI 4) or _BIF */
        UINT64 unit = 0, dcap = 0, fcap = 0, volt = 0;
        ACPI_BUFFER b = { ACPI_ALLOCATE_BUFFER, NULL };
        int bix = ACPI_SUCCESS(AcpiEvaluateObjectTyped(Batteries[i], (char *)"_BIX", NULL, &b, ACPI_TYPE_PACKAGE));
        if (!bix) b.Pointer = NULL, b.Length = ACPI_ALLOCATE_BUFFER;
        if (bix || ACPI_SUCCESS(AcpiEvaluateObjectTyped(Batteries[i], (char *)"_BIF", NULL, &b, ACPI_TYPE_PACKAGE))) {
            ACPI_OBJECT *p = b.Pointer;
            int o = bix ? 1 : 0;
            unit = PkgInt(p, o + 0);
            dcap = PkgInt(p, o + 1);
            fcap = PkgInt(p, o + 2);
            volt = PkgInt(p, o + 4);
            if (!s.Model[0]) {
                PkgStr(p, bix ? 16 : 9, s.Model, sizeof(s.Model));
                PkgStr(p, bix ? 19 : 12, s.Maker, sizeof(s.Maker));
            }
            ACPI_FREE(b.Pointer);
        }
        /* how it is: _BST */
        ACPI_BUFFER c = { ACPI_ALLOCATE_BUFFER, NULL };
        if (ACPI_SUCCESS(AcpiEvaluateObjectTyped(Batteries[i], (char *)"_BST", NULL, &c, ACPI_TYPE_PACKAGE))) {
            ACPI_OBJECT *p = c.Pointer;
            UINT64 state = PkgInt(p, 0), r = PkgInt(p, 1), rem = PkgInt(p, 2), v = PkgInt(p, 3);
            if (state & 1) s.Discharging = 1;
            if (state & 2) s.Charging = 1;
            if (state & 4) s.Critical = 1;
            if (!volt || volt == 0xFFFFFFFF) volt = v;
            /* everything in mWh (mAh times the design voltage in mV, when the unit is mA) */
            #define MWH(x) ((x) == 0xFFFFFFFF ? 0 : unit == 1 ? (x) * (volt && volt != 0xFFFFFFFF ? volt : 11100) / 1000 : (x))
            now += MWH(rem);
            full += MWH(fcap) ? MWH(fcap) : MWH(dcap);
            design += MWH(dcap);
            rate += MWH(r);
            #undef MWH
            ACPI_FREE(c.Pointer);
        }
    }
    if (s.Batteries && full) {
        s.Percent = (int)(now * 100 / full);
        if (s.Percent > 100) s.Percent = 100;
        if (s.Discharging && rate) s.MinutesLeft = (int)(now * 60 / rate);
    }
    s.NowMwh = (unsigned long)now;
    s.FullMwh = (unsigned long)full;
    s.DesignMwh = (unsigned long)design;
    s.RateMw = (unsigned long)rate;
    for (int i = 0; i < NAc; i++) {
        UINT64 v;
        if (Integer(Adapters[i], "_PSR", &v)) s.OnAc = v ? 1 : (s.OnAc == 1 ? 1 : 0);
    }
    if (s.OnAc < 0 && s.Batteries) s.OnAc = s.Discharging ? 0 : 1;
    if (!s.Batteries && s.OnAc < 0) s.OnAc = 1;
    for (int i = 0; i < NLid; i++) {
        UINT64 v;
        if (Integer(Lids[i], "_LID", &v)) s.LidOpen = v ? 1 : 0;
    }
    s.ThermalZones = NZone;
    for (int i = 0; i < NZone; i++) {
        UINT64 t, c;
        if (Integer(Zones[i], "_TMP", &t) && t > 2000 && t < 4500) {
            int tc = (int)t - 2732;
            if (tc > s.TempTenthsC) {
                s.TempTenthsC = tc;
                s.CriticalTenthsC = Integer(Zones[i], "_CRT", &c) && c > 2732 ? (int)c - 2732 : -1;
            }
        }
    }
    unsigned long f = ApxLockAcquire(StatusLock);
    int changed = s.Percent != Status.Percent || s.OnAc != Status.OnAc || s.Charging != Status.Charging ||
                  s.LidOpen != Status.LidOpen || s.Batteries != Status.Batteries || s.TempTenthsC / 10 != Status.TempTenthsC / 10;
    s.Events = Status.Events + (changed ? 1 : 0);
    Status = s;
    ApxLockRelease(StatusLock, f);
    RefreshQueued = 0;
}

static void QueueRefresh(void)
{
    if (RefreshQueued) return;
    RefreshQueued = 1;
    if (ACPI_FAILURE(AcpiOsExecute(OSL_NOTIFY_HANDLER, Refresh, NULL))) RefreshQueued = 0;
}

/* the battery and temperatures move slowly: a look every 15 seconds (and at each notification) */
static void Poller(void *Ctx)
{
    for (;;) {
        ApxSleepMs(15000);
        QueueRefresh();
    }
}

/* ================================================================ the built-in screen's brightness (ACPI video: _BCL, _BCM, _BQC) */
static ACPI_HANDLE Panel;               /* the output device with _BCM */
static UINT64 Levels[64];               /* _BCL's levels (from the third element on), lowest first */
static int NLevels, Level = -1;         /* Level: index into Levels */
static volatile unsigned long BrightEvents;

static ACPI_STATUS FindBcm(ACPI_HANDLE Obj, UINT32 Depth, void *Ctx, void **Ret)
{
    ACPI_HANDLE dev;
    if (Panel || ACPI_FAILURE(AcpiGetParent(Obj, &dev))) return AE_OK;
    ACPI_HANDLE bcl;
    if (ACPI_FAILURE(AcpiGetHandle(dev, (char *)"_BCL", &bcl))) return AE_OK;
    ACPI_BUFFER b = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(dev, (char *)"_BCL", NULL, &b, ACPI_TYPE_PACKAGE))) return AE_OK;
    ACPI_OBJECT *p = b.Pointer;
    for (UINT32 i = 2; i < p->Package.Count && NLevels < 64; i++) {
        UINT64 v = PkgInt(p, i);
        if (v > 100) continue;
        int at = NLevels;
        int dup = 0;
        for (int k = 0; k < NLevels; k++) dup |= Levels[k] == v;
        if (dup) continue;
        while (at > 0 && Levels[at - 1] > v) { Levels[at] = Levels[at - 1]; at--; }
        Levels[at] = v;
        NLevels++;
    }
    ACPI_FREE(b.Pointer);
    if (NLevels >= 2) { Panel = dev; return AE_CTRL_TERMINATE; }
    NLevels = 0;
    return AE_OK;
}

static void BrightnessStart(void)
{
    AcpiWalkNamespace(ACPI_TYPE_METHOD, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, FindBcm, NULL, NULL, NULL);
    if (!Panel) return;
    UINT64 cur;
    Level = NLevels - 1;
    if (Integer(Panel, "_BQC", &cur))
        for (int i = 0; i < NLevels; i++) if (Levels[i] == cur) Level = i;
    /* the OS handles the brightness keys from now on (_DOS: bit 2, no automatic switching or brightness by the firmware) */
    ACPI_HANDLE gfx;
    if (ACPI_SUCCESS(AcpiGetParent(Panel, &gfx))) {
        ACPI_OBJECT arg = { .Integer = { ACPI_TYPE_INTEGER, 4 } };
        ACPI_OBJECT_LIST args = { 1, &arg };
        AcpiEvaluateObject(gfx, (char *)"_DOS", &args, NULL);
    }
    AcpiOsPrintf("brightness: %d levels (%u%% to %u%%), now %u%%\n", NLevels, (unsigned)Levels[0], (unsigned)Levels[NLevels - 1], (unsigned)Levels[Level]);
}

static int SetLevel(int I)
{
    if (!Panel) return -1;
    if (I < 0) I = 0;
    if (I >= NLevels) I = NLevels - 1;
    ACPI_OBJECT arg = { .Integer = { ACPI_TYPE_INTEGER, Levels[I] } };
    ACPI_OBJECT_LIST args = { 1, &arg };
    if (ACPI_FAILURE(AcpiEvaluateObject(Panel, (char *)"_BCM", &args, NULL))) return -1;
    Level = I;
    return 0;
}

int AcpiMgrBrightness(void) { return Panel && Level >= 0 ? (int)Levels[Level] : -1; }
unsigned long AcpiMgrBrightnessEvents(void) { return BrightEvents; }

int AcpiMgrSetBrightness(int Percent)
{
    if (!Panel) return -1;
    int best = 0;
    for (int i = 0; i < NLevels; i++)
        if ((Levels[i] > (UINT64)Percent ? Levels[i] - Percent : Percent - Levels[i]) <
            (Levels[best] > (UINT64)Percent ? Levels[best] - Percent : Percent - Levels[best])) best = i;
    return SetLevel(best);
}

static void BrightnessKey(void *Ctx)
{
    int up = (int)(ACPI_SIZE)Ctx;
    SetLevel(Level + (up ? 1 : -1));
    BrightEvents++;
}

/* ================================================================ events */
static UINT32 PowerButton(void *Ctx) { ApxButtonPressed(0x100); return ACPI_INTERRUPT_HANDLED; }
static UINT32 SleepButton(void *Ctx) { ApxButtonPressed(0x200); return ACPI_INTERRUPT_HANDLED; }

static int IsDevice(ACPI_HANDLE Dev, const char *Hid)
{
    ACPI_DEVICE_INFO *info = NULL;
    int yes = 0;
    if (ACPI_FAILURE(AcpiGetObjectInfo(Dev, &info))) return 0;
    if ((info->Valid & ACPI_VALID_HID) && !strcmp(info->HardwareId.String, Hid)) yes = 1;
    for (UINT32 i = 0; !yes && (info->Valid & ACPI_VALID_CID) && i < info->CompatibleIdList.Count; i++)
        if (!strcmp(info->CompatibleIdList.Ids[i].String, Hid)) yes = 1;
    ACPI_FREE(info);
    return yes;
}

static void Notify(ACPI_HANDLE Dev, UINT32 Value, void *Ctx)
{
    if (Value == 0x80 && IsDevice(Dev, "PNP0C0C")) { ApxButtonPressed(0x100); return; }
    if (Value == 0x80 && IsDevice(Dev, "PNP0C0E")) { ApxButtonPressed(0x200); return; }
    /* the brightness keys (ACPI video: on the panel or its adapter) */
    if ((Value == 0x86 || Value == 0x87) && Panel) { AcpiOsExecute(OSL_NOTIFY_HANDLER, BrightnessKey, (void *)(ACPI_SIZE)(Value == 0x86)); return; }
    /* the lid, a battery, the AC adapter, a thermal zone: look again */
    QueueRefresh();
}

/* ================================================================ start */
int AcpiMgrStart(void)
{
    if (ApxBootOption("/NOACPI")) { ApxPrint("ACPI: left out (/NOACPI)\n"); return 0; }
    ACPI_STATUS st;
#define TRY(what, x) if (ACPI_FAILURE(st = (x))) { AcpiOsPrintf("%s failed: %s; carrying on without ACPICA\n", what, AcpiFormatException(st)); return 0; }
    TRY("AcpiInitializeSubsystem", AcpiInitializeSubsystem());
    TRY("AcpiInitializeTables", AcpiInitializeTables(NULL, 32, FALSE));
    TRY("AcpiLoadTables", AcpiLoadTables());
    StatusLock = ApxLockCreate();
    EcStart();
    TRY("AcpiEnableSubsystem", AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION));
    TRY("AcpiInitializeObjects", AcpiInitializeObjects(ACPI_FULL_INITIALIZATION));
    Running = 1;

    /* interrupts through the 8259s (the PIC model): \_PIC(0) */
    ACPI_OBJECT arg = { .Integer = { ACPI_TYPE_INTEGER, 0 } };
    ACPI_OBJECT_LIST args = { 1, &arg };
    AcpiEvaluateObject(NULL, (char *)"\\_PIC", &args, NULL);

    AcpiInstallFixedEventHandler(ACPI_EVENT_POWER_BUTTON, PowerButton, NULL);
    AcpiInstallFixedEventHandler(ACPI_EVENT_SLEEP_BUTTON, SleepButton, NULL);
    AcpiInstallNotifyHandler(ACPI_ROOT_OBJECT, ACPI_SYSTEM_NOTIFY | ACPI_DEVICE_NOTIFY, Notify, NULL);
    EcEnableEvents();

    AcpiGetDevices((char *)"PNP0C0A", Collect, (void *)0, NULL);
    AcpiGetDevices((char *)"ACPI0003", Collect, (void *)1, NULL);
    AcpiGetDevices((char *)"PNP0C0D", Collect, (void *)2, NULL);
    AcpiWalkNamespace(ACPI_TYPE_THERMAL, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, CollectZone, NULL, NULL, NULL);

    BrightnessStart();

    /* the GPEs that have methods (_Lxx, _Exx) on, the rest stay off */
    AcpiUpdateAllGpes();

    Refresh(NULL);
    ApxStartThread(Poller, NULL, "ACPI power");

    ACPI_TABLE_HEADER *fadt = NULL;
    AcpiGetTable((char *)ACPI_SIG_FADT, 1, &fadt);
    snprintf(Describe, sizeof(Describe), "ACPI %u.%u (ACPICA %08X)%s%s%s, %d batter%s, %d thermal zone%s, sleep (S3) %s",
             fadt ? fadt->Revision : 0, fadt && fadt->Length > 131 ? ((ACPI_TABLE_FADT *)fadt)->MinorRevision & 15 : 0,
             ACPI_CA_VERSION, Ec.Present ? ", embedded controller" : "", NLid ? ", lid" : "", NAc ? ", AC adapter" : "",
             NBat, NBat == 1 ? "y" : "ies", NZone, NZone == 1 ? "" : "s", AcpiMgrCanSleep() ? "available" : "not available");
    AcpiOsPrintf("%s\n", Describe);
    if (Status.Batteries || Status.ThermalZones || Status.LidOpen >= 0)
        AcpiOsPrintf("battery %d%%%s%s (%s %s), %s, lid %s, %d.%d C\n", Status.Percent, Status.Charging ? " charging" : "",
                     Status.Discharging ? " discharging" : "", Status.Maker, Status.Model, Status.OnAc == 1 ? "on AC" : Status.OnAc == 0 ? "on battery" : "AC unknown",
                     Status.LidOpen == 1 ? "open" : Status.LidOpen == 0 ? "shut" : "none", Status.TempTenthsC / 10, Status.TempTenthsC % 10);
    return 1;
#undef TRY
}

int AcpiMgrRunning(void) { return Running; }

/* ------------------------------------------------------------ processor idle states (Milestone 36) */
static ACPI_HANDLE FirstCpu;
static ACPI_STATUS CpuFound(ACPI_HANDLE Obj, UINT32 Level, void *Ctx, void **Ret)
{
    (void)Level; (void)Ctx; (void)Ret;
    if (!FirstCpu) FirstCpu = Obj;
    return AE_CTRL_TERMINATE;
}

static void TellFirmware(ACPI_HANDLE Cpu, unsigned long Caps)
{
    /* _OSC with Intel's processor UUID, else the older _PDC: what ApexOS can do */
    static const UINT8 uuid[16] = { 0x16, 0xA6, 0x77, 0x40, 0x0C, 0x29, 0xBE, 0x47, 0x9E, 0xBD, 0xD8, 0x70, 0x58, 0x71, 0x39, 0x53 };
    UINT32 caps[2] = { 0, (UINT32)Caps };
    ACPI_OBJECT a[4];
    a[0].Type = ACPI_TYPE_BUFFER; a[0].Buffer.Length = 16; a[0].Buffer.Pointer = (UINT8 *)uuid;
    a[1].Type = ACPI_TYPE_INTEGER; a[1].Integer.Value = 1;
    a[2].Type = ACPI_TYPE_INTEGER; a[2].Integer.Value = 2;
    a[3].Type = ACPI_TYPE_BUFFER; a[3].Buffer.Length = sizeof(caps); a[3].Buffer.Pointer = (UINT8 *)caps;
    ACPI_OBJECT_LIST l = { 4, a };
    ACPI_BUFFER out = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_SUCCESS(AcpiEvaluateObject(Cpu, (char *)"_OSC", &l, &out))) { ACPI_FREE(out.Pointer); return; }
    UINT32 pdc[3] = { 1, 1, (UINT32)Caps };
    ACPI_OBJECT b = { .Buffer = { ACPI_TYPE_BUFFER, sizeof(pdc), (UINT8 *)pdc } };
    ACPI_OBJECT_LIST pl = { 1, &b };
    AcpiEvaluateObject(Cpu, (char *)"_PDC", &pl, NULL);
}

int AcpiMgrIdleStates(APX_CSTATE *Out, int Max, unsigned long PdcCaps)
{
    if (!Running) return 0;
    FirstCpu = NULL;
    AcpiWalkNamespace(ACPI_TYPE_PROCESSOR, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, CpuFound, NULL, NULL, NULL);
    if (!FirstCpu) AcpiGetDevices((char *)"ACPI0007", CpuFound, NULL, NULL);
    if (!FirstCpu) return 0;
    TellFirmware(FirstCpu, PdcCaps);
    ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
    if (ACPI_FAILURE(AcpiEvaluateObject(FirstCpu, (char *)"_CST", NULL, &buf))) return 0;
    ACPI_OBJECT *p = buf.Pointer;
    int n = 0;
    if (p && p->Type == ACPI_TYPE_PACKAGE && p->Package.Count >= 2) {
        for (UINT32 i = 1; i < p->Package.Count && n < Max; i++) {
            ACPI_OBJECT *e = &p->Package.Elements[i];
            if (e->Type != ACPI_TYPE_PACKAGE || e->Package.Count < 4) continue;
            ACPI_OBJECT *reg = &e->Package.Elements[0];
            if (reg->Type != ACPI_TYPE_BUFFER || reg->Buffer.Length < 15) continue;
            UINT8 *r = reg->Buffer.Pointer;
            /* a Generic Register descriptor: 0x82, length, space id, bit width (vendor), bit offset (class), access size, address */
            if (r[0] != 0x82 || r[3] != 0x7F) continue;              /* only FFixedHW: MWAIT */
            UINT64 hint;
            memcpy(&hint, r + 7, 8);
            Out[n].Type = (unsigned char)e->Package.Elements[1].Integer.Value;
            Out[n].Hint = (unsigned long)hint;
            Out[n].LatencyUs = (unsigned long)e->Package.Elements[2].Integer.Value;
            Out[n].PowerMw = (unsigned long)e->Package.Elements[3].Integer.Value;
            n++;
        }
    }
    ACPI_FREE(buf.Pointer);
    return n;
}

void AcpiMgrPowerStatus(APX_POWER_STATUS *Out)
{
    if (!Running) {
        memset(Out, 0, sizeof(*Out));
        Out->Percent = Out->MinutesLeft = Out->LidOpen = Out->TempTenthsC = Out->CriticalTenthsC = -1;
        Out->OnAc = 1;
        return;
    }
    unsigned long f = ApxLockAcquire(StatusLock);
    *Out = Status;
    ApxLockRelease(StatusLock, f);
}

void AcpiMgrDescribe(char *Out, unsigned long Size)
{
    snprintf(Out, Size, "%s", Running ? Describe : "ACPI tables only (no AML interpreter)");
}

int AcpiMgrPowerOff(void)
{
    if (!Running) return -1;
    if (ACPI_FAILURE(AcpiEnterSleepStatePrep(ACPI_STATE_S5))) return -1;
    __asm__ volatile("cli");
    AcpiEnterSleepState(ACPI_STATE_S5);
    return -1;
}

int AcpiMgrRestart(void)
{
    if (!Running) return -1;
    AcpiReset();
    ApxStallUs(100000);
    return -1;
}

int AcpiMgrCanSleep(void)
{
    UINT8 a, b;
    return Running && ACPI_SUCCESS(AcpiGetSleepTypeData(ACPI_STATE_S3, &a, &b));
}

int AcpiMgrSleep(void) { return -1; }
