/*
 * time.c - NT system time: 100 ns intervals since January 1, 1601 (UTC)
 */
#include "../inc/apex.h"

#define TICKS_PER_SECOND    10000000LL
#define DAYS_1601_TO_1970   134774LL

/* days since 1970-01-01 for a civil date (H. Hinnant's algorithm) */
static LONGLONG DaysFromCivil(LONGLONG y, ULONG m, ULONG d)
{
    y -= m <= 2;
    LONGLONG era = (y >= 0 ? y : y - 399) / 400;
    ULONG yoe = (ULONG)(y - era * 400);
    ULONG doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    ULONG doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (LONGLONG)doe - 719468;
}

static VOID CivilFromDays(LONGLONG z, LONGLONG *y, ULONG *m, ULONG *d)
{
    z += 719468;
    LONGLONG era = (z >= 0 ? z : z - 146096) / 146097;
    ULONG doe = (ULONG)(z - era * 146097);
    ULONG yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    ULONG doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    ULONG mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (LONGLONG)yoe + era * 400 + (*m <= 2);
}

BOOLEAN RtlTimeFieldsToTime(PTIME_FIELDS F, PLARGE_INTEGER Time)
{
    if (F->Month < 1 || F->Month > 12 || F->Day < 1 || F->Day > 31) return FALSE;
    LONGLONG days = DaysFromCivil(F->Year, F->Month, F->Day) + DAYS_1601_TO_1970;
    LONGLONG secs = days * 86400 + F->Hour * 3600 + F->Minute * 60 + F->Second;
    Time->QuadPart = secs * TICKS_PER_SECOND + (LONGLONG)F->Milliseconds * 10000;
    return TRUE;
}

VOID RtlTimeToTimeFields(PLARGE_INTEGER Time, PTIME_FIELDS F)
{
    LONGLONG t = Time->QuadPart;
    LONGLONG secs = t / TICKS_PER_SECOND;
    LONGLONG days = secs / 86400;
    LONGLONG rem = secs % 86400;
    LONGLONG y;
    ULONG m, d;
    CivilFromDays(days - DAYS_1601_TO_1970, &y, &m, &d);
    F->Year = (SHORT)y;
    F->Month = (SHORT)m;
    F->Day = (SHORT)d;
    F->Hour = (SHORT)(rem / 3600);
    F->Minute = (SHORT)((rem / 60) % 60);
    F->Second = (SHORT)(rem % 60);
    F->Milliseconds = (SHORT)((t % TICKS_PER_SECOND) / 10000);
    F->Weekday = (SHORT)((days + 1) % 7);          /* 1601-01-01 was a Monday */
}

/* boot time from the RTC once, then advanced by the clock tick */
VOID KeQuerySystemTime(PLARGE_INTEGER Time)
{
    static LONGLONG BootTime;
    static BOOLEAN Ready;
    if (!Ready) {
        TIME_FIELDS tf;
        LARGE_INTEGER now;
        HalQueryRealTimeClock(&tf);
        RtlTimeFieldsToTime(&tf, &now);
        BootTime = now.QuadPart - (LONGLONG)KeQueryTickCount() * 10000;
        Ready = TRUE;
    }
    Time->QuadPart = BootTime + (LONGLONG)KeQueryTickCount() * 10000;
}
