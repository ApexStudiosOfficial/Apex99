/*
 * oslapex.c - ACPICA's OS services layer on ApexOS (Milestone 35): memory, locks, semaphores,
 * threads, the SCI, ports and PCI, all through kernel/hal/acpiglue.c.
 */
#include "acpi.h"
#include "accommon.h"
#include "apxacpi.h"

#define _COMPONENT ACPI_OS_SERVICES
ACPI_MODULE_NAME("oslapex")

/* ---------------------------------------------------------------- the C library ACPICA needs and the kernel hasn't */
int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

unsigned long strtoul(const char *s, char **e, int base)
{
    unsigned long v = 0;
    while (*s == ' ' || *s == '\t') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0) base = s[0] == '0' ? 8 : 10;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 10 : *s >= 'A' && *s <= 'Z' ? *s - 'A' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (e) *e = (char *)s;
    return v;
}

/* ---------------------------------------------------------------- start and stop */
ACPI_STATUS AcpiOsInitialize(void) { return AE_OK; }
ACPI_STATUS AcpiOsTerminate(void) { return AE_OK; }

ACPI_PHYSICAL_ADDRESS AcpiOsGetRootPointer(void) { return (ACPI_PHYSICAL_ADDRESS)ApxRsdp(); }

ACPI_STATUS AcpiOsPredefinedOverride(const ACPI_PREDEFINED_NAMES *InitVal, ACPI_STRING *NewVal)
{
    *NewVal = NULL;
    /* \_OS_: what Windows says, which is what firmware is tested against */
    if (!strcmp(InitVal->Name, "_OS_")) *NewVal = (ACPI_STRING)"Microsoft Windows NT";
    return AE_OK;
}

ACPI_STATUS AcpiOsTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_TABLE_HEADER **NewTable) { *NewTable = NULL; return AE_OK; }
ACPI_STATUS AcpiOsPhysicalTableOverride(ACPI_TABLE_HEADER *ExistingTable, ACPI_PHYSICAL_ADDRESS *NewAddress, UINT32 *NewTableLength)
{
    *NewAddress = 0;
    return AE_OK;
}

/* ---------------------------------------------------------------- memory */
void *AcpiOsMapMemory(ACPI_PHYSICAL_ADDRESS Where, ACPI_SIZE Length) { return ApxMap(Where, (unsigned long)Length); }
void AcpiOsUnmapMemory(void *LogicalAddress, ACPI_SIZE Size) { }      /* ApexOS's I/O mappings stay */

ACPI_STATUS AcpiOsGetPhysicalAddress(void *LogicalAddress, ACPI_PHYSICAL_ADDRESS *PhysicalAddress)
{
    *PhysicalAddress = ApxPhys(LogicalAddress);
    return AE_OK;
}

void *AcpiOsAllocate(ACPI_SIZE Size) { return ApxAlloc((unsigned long)Size); }
void AcpiOsFree(void *Memory) { ApxFree(Memory); }

BOOLEAN AcpiOsReadable(void *Pointer, ACPI_SIZE Length) { return TRUE; }
BOOLEAN AcpiOsWritable(void *Pointer, ACPI_SIZE Length) { return TRUE; }

/* ---------------------------------------------------------------- threads */
ACPI_THREAD_ID AcpiOsGetThreadId(void) { unsigned long id = ApxThreadId(); return id ? id : 0xFFFFFFF0u; }

typedef struct { ACPI_OSD_EXEC_CALLBACK Fn; void *Ctx; } EXEC;
static void ExecThunk(void *P)
{
    EXEC e = *(EXEC *)P;
    ApxFree(P);
    e.Fn(e.Ctx);
}

ACPI_STATUS AcpiOsExecute(ACPI_EXECUTE_TYPE Type, ACPI_OSD_EXEC_CALLBACK Function, void *Context)
{
    EXEC *e = ApxAlloc(sizeof(EXEC));
    if (!e) return AE_NO_MEMORY;
    e->Fn = Function;
    e->Ctx = Context;
    if (ApxQueueWork(ExecThunk, e)) { ApxFree(e); return AE_NO_MEMORY; }
    return AE_OK;
}

void AcpiOsWaitEventsComplete(void) { ApxWaitWork(); }
void AcpiOsSleep(UINT64 Milliseconds) { ApxSleepMs((unsigned long)Milliseconds); }
void AcpiOsStall(UINT32 Microseconds) { ApxStallUs(Microseconds); }
UINT64 AcpiOsGetTimer(void) { return ApxTime100ns(); }

/* ---------------------------------------------------------------- semaphores and locks */
ACPI_STATUS AcpiOsCreateSemaphore(UINT32 MaxUnits, UINT32 InitialUnits, ACPI_SEMAPHORE *OutHandle)
{
    if (!OutHandle) return AE_BAD_PARAMETER;
    *OutHandle = ApxSemCreate(MaxUnits, InitialUnits);
    return *OutHandle ? AE_OK : AE_NO_MEMORY;
}

ACPI_STATUS AcpiOsDeleteSemaphore(ACPI_SEMAPHORE Handle)
{
    if (!Handle) return AE_BAD_PARAMETER;
    ApxSemDelete(Handle);
    return AE_OK;
}

ACPI_STATUS AcpiOsWaitSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units, UINT16 Timeout)
{
    if (!Handle) return AE_BAD_PARAMETER;
    return ApxSemWait(Handle, Units, Timeout) ? AE_TIME : AE_OK;
}

ACPI_STATUS AcpiOsSignalSemaphore(ACPI_SEMAPHORE Handle, UINT32 Units)
{
    if (!Handle) return AE_BAD_PARAMETER;
    ApxSemSignal(Handle, Units);
    return AE_OK;
}

ACPI_STATUS AcpiOsCreateLock(ACPI_SPINLOCK *OutHandle)
{
    *OutHandle = ApxLockCreate();
    return *OutHandle ? AE_OK : AE_NO_MEMORY;
}

void AcpiOsDeleteLock(ACPI_SPINLOCK Handle) { ApxLockDelete(Handle); }
ACPI_CPU_FLAGS AcpiOsAcquireLock(ACPI_SPINLOCK Handle) { return ApxLockAcquire(Handle); }
void AcpiOsReleaseLock(ACPI_SPINLOCK Handle, ACPI_CPU_FLAGS Flags) { ApxLockRelease(Handle, Flags); }

/* ---------------------------------------------------------------- the SCI */
static void *SciHandle;
static ACPI_OSD_HANDLER SciFn;
static void *SciCtx;

static int SciThunk(void *Ctx) { return SciFn(SciCtx) == ACPI_INTERRUPT_HANDLED; }

ACPI_STATUS AcpiOsInstallInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine, void *Context)
{
    if (InterruptNumber >= 16 || InterruptNumber == 2 || SciHandle) return AE_BAD_PARAMETER;
    SciFn = ServiceRoutine;
    SciCtx = Context;
    ApxReleaseOldSci();
    return ApxConnectIrq(InterruptNumber, SciThunk, NULL, &SciHandle) ? AE_ERROR : AE_OK;
}

ACPI_STATUS AcpiOsRemoveInterruptHandler(UINT32 InterruptNumber, ACPI_OSD_HANDLER ServiceRoutine)
{
    ApxDisconnectIrq(SciHandle);
    SciHandle = NULL;
    return AE_OK;
}

/* ---------------------------------------------------------------- memory, ports and PCI as the AML sees them */
ACPI_STATUS AcpiOsReadMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 *Value, UINT32 Width)
{
    volatile void *p = ApxMap(Address, Width / 8);
    if (!p) return AE_ERROR;
    switch (Width) {
    case 8: *Value = *(volatile UINT8 *)p; break;
    case 16: *Value = *(volatile UINT16 *)p; break;
    case 32: *Value = *(volatile UINT32 *)p; break;
    case 64: *Value = *(volatile UINT64 *)p; break;
    default: return AE_BAD_PARAMETER;
    }
    return AE_OK;
}

ACPI_STATUS AcpiOsWriteMemory(ACPI_PHYSICAL_ADDRESS Address, UINT64 Value, UINT32 Width)
{
    volatile void *p = ApxMap(Address, Width / 8);
    if (!p) return AE_ERROR;
    switch (Width) {
    case 8: *(volatile UINT8 *)p = (UINT8)Value; break;
    case 16: *(volatile UINT16 *)p = (UINT16)Value; break;
    case 32: *(volatile UINT32 *)p = (UINT32)Value; break;
    case 64: *(volatile UINT64 *)p = Value; break;
    default: return AE_BAD_PARAMETER;
    }
    return AE_OK;
}

ACPI_STATUS AcpiOsReadPort(ACPI_IO_ADDRESS Address, UINT32 *Value, UINT32 Width)
{
    *Value = (UINT32)ApxInPort((unsigned long)Address, Width);
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePort(ACPI_IO_ADDRESS Address, UINT32 Value, UINT32 Width)
{
    ApxOutPort((unsigned long)Address, Value, Width);
    return AE_OK;
}

ACPI_STATUS AcpiOsReadPciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 *Value, UINT32 Width)
{
    if (Width == 64) {
        *Value = ApxPciRead(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg, 32) |
                 (UINT64)ApxPciRead(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg + 4, 32) << 32;
    } else *Value = ApxPciRead(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg, Width);
    return AE_OK;
}

ACPI_STATUS AcpiOsWritePciConfiguration(ACPI_PCI_ID *PciId, UINT32 Reg, UINT64 Value, UINT32 Width)
{
    if (Width == 64) {
        ApxPciWrite(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg, (UINT32)Value, 32);
        ApxPciWrite(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg + 4, (UINT32)(Value >> 32), 32);
    } else ApxPciWrite(PciId->Segment, PciId->Bus, PciId->Device, PciId->Function, Reg, Value, Width);
    return AE_OK;
}

/* ---------------------------------------------------------------- messages */
static char Line[512];
static unsigned LineLen;

void ACPI_INTERNAL_VAR_XFACE AcpiOsPrintf(const char *Format, ...)
{
    va_list a;
    va_start(a, Format);
    AcpiOsVprintf(Format, a);
    va_end(a);
}

void AcpiOsVprintf(const char *Format, va_list Args)
{
    char b[256];
    vsnprintf(b, sizeof(b), Format, Args);
    /* whole lines to the debug log, with "ACPI: " in front */
    for (char *p = b; *p; p++) {
        if (*p == '\n' || LineLen >= sizeof(Line) - 8) {
            Line[LineLen] = 0;
            char out[540];
            snprintf(out, sizeof(out), strncmp(Line, "ACPI", 4) ? "ACPI: %s\n" : "%s\n", Line);
            ApxPrint(out);
            LineLen = 0;
            if (*p == '\n') continue;
        }
        Line[LineLen++] = *p;
    }
}

void AcpiOsRedirectOutput(void *Destination) { }

ACPI_STATUS AcpiOsSignal(UINT32 Function, void *Info)
{
    if (Function == ACPI_SIGNAL_FATAL) ApxFatal("the firmware's AML raised a fatal error (Fatal opcode)");
    return AE_OK;
}

ACPI_STATUS AcpiOsEnterSleep(UINT8 SleepState, UINT32 RegaValue, UINT32 RegbValue) { return AE_OK; }

ACPI_STATUS AcpiOsGetLine(char *Buffer, UINT32 BufferLength, UINT32 *BytesRead) { return AE_NOT_IMPLEMENTED; }
