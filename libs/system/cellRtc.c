/*
 * ps3recomp - cellRtc HLE implementation
 *
 * Real-time clock using host system time.
 * PS3 epoch: Jan 1, 0001 00:00:00.000000 UTC
 * Tick unit: microseconds
 */

#include "cellRtc.h"
#include "../../runtime/ppu/ppu_memory.h"   /* vm_base, vm_read/write (guest mem) */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>   /* abs */
#include <time.h>

#ifdef _WIN32
#  include <windows.h>
#  include <sys/timeb.h>
#else
#  include <sys/time.h>
#endif

/* Seconds between PS3 epoch (0001-01-01) and Unix epoch (1970-01-01) */
#define PS3_UNIX_EPOCH_DIFF  62135596800ULL

/* Microseconds per second */
#define USEC_PER_SEC  1000000ULL

/* ---------------------------------------------------------------------------
 * Internal helpers
 * -----------------------------------------------------------------------*/

/* Get current Unix time in microseconds */
static u64 get_host_time_usec(void)
{
#ifdef _WIN32
    struct _timeb tb;
    _ftime_s(&tb);
    return (u64)tb.time * USEC_PER_SEC + (u64)tb.millitm * 1000ULL;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (u64)tv.tv_sec * USEC_PER_SEC + (u64)tv.tv_usec;
#endif
}

/* Convert Unix time_t to PS3 tick */
static u64 time_t_to_tick(s64 t)
{
    return ((u64)t + PS3_UNIX_EPOCH_DIFF) * USEC_PER_SEC;
}

/* Convert PS3 tick to Unix time_t */
static s64 tick_to_time_t(u64 tick)
{
    return (s64)(tick / USEC_PER_SEC) - (s64)PS3_UNIX_EPOCH_DIFF;
}

/* Fill CellRtcDateTime from struct tm + microseconds */
static void tm_to_datetime(const struct tm* t, u32 usec, CellRtcDateTime* dt)
{
    dt->year        = (u16)(t->tm_year + 1900);
    dt->month       = (u16)(t->tm_mon + 1);
    dt->day         = (u16)t->tm_mday;
    dt->hour        = (u16)t->tm_hour;
    dt->minute      = (u16)t->tm_min;
    dt->second      = (u16)t->tm_sec;
    dt->microsecond = usec;
}

/* Convert CellRtcDateTime to struct tm */
static struct tm datetime_to_tm(const CellRtcDateTime* dt)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year  = dt->year - 1900;
    t.tm_mon   = dt->month - 1;
    t.tm_mday  = dt->day;
    t.tm_hour  = dt->hour;
    t.tm_min   = dt->minute;
    t.tm_sec   = dt->second;
    t.tm_isdst = -1;
    return t;
}

static int is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static const int s_days_in_month[12] = {
    31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

/* Unix seconds to a UTC date, and back, for every date a tick can hold (year 1 on). The CRT's own calls stop short:
 * on Windows gmtime_s fails before 1970 and after 3000 and fills every field with -1, which came out as a wrong date
 * and, in the RFC 2822 text, as a name read from before its table. Days are counted from 0000-03-01, so a leap day
 * is the last of its year (400 years = 146097 days). */
static void rtc_gmtime(s64 unix_sec, struct tm* out)
{
    s64 days = unix_sec / 86400, sec = unix_sec % 86400;
    if (sec < 0) { sec += 86400; days--; }
    const s64 z = days + 719468;                               /* from 0000-03-01 */
    const s64 era = (z >= 0 ? z : z - 146096) / 146097;
    const s64 doe = z - era * 146097;                          /* 0..146096 */
    const s64 yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const s64 doy = doe - (365 * yoe + yoe / 4 - yoe / 100);   /* from March 1 */
    const s64 mp  = (5 * doy + 2) / 153;                       /* 0 = March */
    memset(out, 0, sizeof *out);
    out->tm_mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    out->tm_mon  = (int)(mp < 10 ? mp + 2 : mp - 10);
    out->tm_year = (int)(yoe + era * 400 + (out->tm_mon < 2) - 1900);
    out->tm_hour = (int)(sec / 3600);
    out->tm_min  = (int)(sec / 60 % 60);
    out->tm_sec  = (int)(sec % 60);
    out->tm_wday = (int)(((days + 4) % 7 + 7) % 7);            /* 1970-01-01 was a Thursday */
}

/* Fields outside their range carry over, as with timegm. */
static s64 rtc_timegm(const struct tm* t)
{
    s64 y = (s64)t->tm_year + 1900 + t->tm_mon / 12;
    int m = t->tm_mon % 12;
    if (m < 0) { m += 12; y--; }
    if (m < 2) y--;
    const s64 era = (y >= 0 ? y : y - 399) / 400;
    const s64 yoe = y - era * 400;
    const s64 doy = (153 * (m < 2 ? m + 10 : m - 2) + 2) / 5;
    const s64 days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy + t->tm_mday - 1 - 719468;
    return days * 86400 + (s64)t->tm_hour * 3600 + (s64)t->tm_min * 60 + t->tm_sec;
}

/* How far the PC's local time is ahead of UTC now, summer time included. */
static s64 rtc_local_offset(void)
{
    const time_t now = time(NULL);
    struct tm local_tm;
#ifdef _WIN32
    localtime_s(&local_tm, &now);
#else
    localtime_r(&now, &local_tm);
#endif
    return rtc_timegm(&local_tm) - (s64)now;
}

/* Day of week names for RFC formatting */
static const char* s_dow_names[] = {
    "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};
static const char* s_month_names[] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

/* ---------------------------------------------------------------------------
 * Guest/host dual-mode accessors.
 *
 * Public entry points receive GUEST addresses (the generic HLE adapter passes
 * PPC registers raw), but internal helpers (TickAdd*) call the same functions
 * with HOST stack locals. Values in guest memory are BIG-ENDIAN, so a plain
 * pointer translation is not enough — each field store must byte-swap.
 * Discriminate by value: guest EAs are < 4GB, host pointers are not.
 * -----------------------------------------------------------------------*/
static int rtc_is_guest(const void* p)
{
    uintptr_t v = (uintptr_t)p;
    return v && v < 0x100000000ull;
}
static char* rtc_str(char* p)
{
    return rtc_is_guest(p) ? (char*)(vm_base + (uint32_t)(uintptr_t)p) : p;
}
static u64 rtc_tick_read(const CellRtcTick* p)
{
    return rtc_is_guest(p) ? vm_read64((uint32_t)(uintptr_t)p) : p->tick;
}
static void rtc_tick_write(CellRtcTick* p, u64 t)
{
    if (rtc_is_guest(p)) vm_write64((uint32_t)(uintptr_t)p, t);
    else                 p->tick = t;
}
static void rtc_dt_write(CellRtcDateTime* p, const CellRtcDateTime* v)
{
    if (rtc_is_guest(p)) {
        uint32_t ea = (uint32_t)(uintptr_t)p;
        vm_write16(ea + 0,  v->year);
        vm_write16(ea + 2,  v->month);
        vm_write16(ea + 4,  v->day);
        vm_write16(ea + 6,  v->hour);
        vm_write16(ea + 8,  v->minute);
        vm_write16(ea + 10, v->second);
        vm_write32(ea + 12, v->microsecond);
    } else {
        *p = *v;
    }
}
static void rtc_dt_read(const CellRtcDateTime* p, CellRtcDateTime* v)
{
    if (rtc_is_guest(p)) {
        uint32_t ea = (uint32_t)(uintptr_t)p;
        v->year        = vm_read16(ea + 0);
        v->month       = vm_read16(ea + 2);
        v->day         = vm_read16(ea + 4);
        v->hour        = vm_read16(ea + 6);
        v->minute      = vm_read16(ea + 8);
        v->second      = vm_read16(ea + 10);
        v->microsecond = vm_read32(ea + 12);
    } else {
        *v = *p;
    }
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellRtcGetCurrentTick(CellRtcTick* pTick)
{
    if (!pTick)
        return CELL_EINVAL;

    u64 unix_usec = get_host_time_usec();
    rtc_tick_write(pTick, unix_usec + PS3_UNIX_EPOCH_DIFF * USEC_PER_SEC);

    return CELL_OK;
}

/* cellRtcGetCurrentClock(CellRtcDateTime* pClock, s32 iTimeZone) — UTC shifted
 * by iTimeZone minutes. LBP's boot path imports this (was missing entirely). */
s32 cellRtcGetCurrentClock(CellRtcDateTime* pClock, s32 iTimeZone)
{
    if (!pClock)
        return CELL_EINVAL;

    u64 host_usec = get_host_time_usec();
    host_usec += (u64)((s64)iTimeZone * 60 * (s64)USEC_PER_SEC);
    time_t t = (time_t)(host_usec / USEC_PER_SEC);
    u32 usec = (u32)(host_usec % USEC_PER_SEC);

    struct tm tm_val;
    rtc_gmtime((s64)t, &tm_val);
    CellRtcDateTime dt;
    tm_to_datetime(&tm_val, usec, &dt);
    rtc_dt_write(pClock, &dt);
    return CELL_OK;
}

s32 cellRtcGetCurrentClockLocalTime(CellRtcDateTime* pClock)
{
    if (!pClock)
        return CELL_EINVAL;

    u64 host_usec = get_host_time_usec();
    time_t t = (time_t)(host_usec / USEC_PER_SEC);
    u32 usec = (u32)(host_usec % USEC_PER_SEC);

    struct tm local_tm;
#ifdef _WIN32
    localtime_s(&local_tm, &t);
#else
    localtime_r(&t, &local_tm);
#endif

    CellRtcDateTime dt_l;
    tm_to_datetime(&local_tm, usec, &dt_l);
    rtc_dt_write(pClock, &dt_l);
    return CELL_OK;
}

s32 cellRtcGetCurrentClockUtc(CellRtcDateTime* pClock)
{
    if (!pClock)
        return CELL_EINVAL;

    u64 host_usec = get_host_time_usec();
    time_t t = (time_t)(host_usec / USEC_PER_SEC);
    u32 usec = (u32)(host_usec % USEC_PER_SEC);

    struct tm utc_tm;
    rtc_gmtime((s64)t, &utc_tm);

    CellRtcDateTime dt_u;
    tm_to_datetime(&utc_tm, usec, &dt_u);
    rtc_dt_write(pClock, &dt_u);
    return CELL_OK;
}

s32 cellRtcGetTime_t(const CellRtcTick* pTick, s64* pTime)
{
    if (!pTick || !pTime)
        return CELL_EINVAL;

    {
        s64 t = tick_to_time_t(rtc_tick_read(pTick));
        if (rtc_is_guest(pTime)) vm_write64((uint32_t)(uintptr_t)pTime, (u64)t);
        else                     *pTime = t;
    }
    return CELL_OK;
}

s32 cellRtcSetTime_t(CellRtcTick* pTick, s64 iTime)
{
    if (!pTick)
        return CELL_EINVAL;

    rtc_tick_write(pTick, time_t_to_tick(iTime));
    return CELL_OK;
}

s32 cellRtcTickAddYears(CellRtcTick* pTick0, const CellRtcTick* pTick1, s32 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    /* Convert tick to datetime, add years, convert back */
    CellRtcDateTime dt;
    cellRtcSetTick(&dt, pTick1);
    dt.year = (u16)((s32)dt.year + iAdd);

    /* Clamp Feb 29 -> Feb 28 if not leap year */
    if (dt.month == 2 && dt.day == 29 && !is_leap_year(dt.year))
        dt.day = 28;

    cellRtcGetTick(&dt, pTick0);
    return CELL_OK;
}

s32 cellRtcTickAddMonths(CellRtcTick* pTick0, const CellRtcTick* pTick1, s32 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    CellRtcDateTime dt;
    cellRtcSetTick(&dt, pTick1);

    s32 total_months = (s32)(dt.year - 1) * 12 + (s32)(dt.month - 1) + iAdd;
    if (total_months < 0) total_months = 0;

    dt.year  = (u16)(total_months / 12 + 1);
    dt.month = (u16)(total_months % 12 + 1);

    /* Clamp day */
    s32 max_day = cellRtcGetDaysInMonth((s32)dt.year, (s32)dt.month);
    if (dt.day > (u16)max_day)
        dt.day = (u16)max_day;

    cellRtcGetTick(&dt, pTick0);
    return CELL_OK;
}

s32 cellRtcTickAddDays(CellRtcTick* pTick0, const CellRtcTick* pTick1, s32 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    rtc_tick_write(pTick0, rtc_tick_read(pTick1) + (u64)((s64)iAdd * 24LL * 3600LL * USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcTickAddHours(CellRtcTick* pTick0, const CellRtcTick* pTick1, s32 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    rtc_tick_write(pTick0, rtc_tick_read(pTick1) + (u64)((s64)iAdd * 3600LL * USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcTickAddMinutes(CellRtcTick* pTick0, const CellRtcTick* pTick1, s32 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    rtc_tick_write(pTick0, rtc_tick_read(pTick1) + (u64)((s64)iAdd * 60LL * USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcTickAddSeconds(CellRtcTick* pTick0, const CellRtcTick* pTick1, s64 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    rtc_tick_write(pTick0, rtc_tick_read(pTick1) + (u64)(iAdd * (s64)USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcTickAddMicroseconds(CellRtcTick* pTick0, const CellRtcTick* pTick1, s64 iAdd)
{
    if (!pTick0 || !pTick1)
        return CELL_EINVAL;

    rtc_tick_write(pTick0, rtc_tick_read(pTick1) + (u64)iAdd);
    return CELL_OK;
}

s32 cellRtcConvertLocalTimeToUtc(const CellRtcTick* pLocalTime, CellRtcTick* pUtc)
{
    if (!pLocalTime || !pUtc)
        return CELL_EINVAL;

    const s64 offset_sec = rtc_local_offset();

    rtc_tick_write(pUtc, rtc_tick_read(pLocalTime) - (u64)(offset_sec * (s64)USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcConvertUtcToLocalTime(const CellRtcTick* pUtc, CellRtcTick* pLocalTime)
{
    if (!pUtc || !pLocalTime)
        return CELL_EINVAL;

    const s64 offset_sec = rtc_local_offset();

    rtc_tick_write(pLocalTime, rtc_tick_read(pUtc) + (u64)(offset_sec * (s64)USEC_PER_SEC));
    return CELL_OK;
}

s32 cellRtcFormatRfc2822(char* pszDateTime, const CellRtcTick* pTick, s32 iTimeZoneMinutes)
{
    if (!pszDateTime || !pTick)
        return CELL_EINVAL;

    /* Convert tick to time_t, apply timezone offset */
    s64 unix_time = tick_to_time_t(rtc_tick_read(pTick));
    unix_time += (s64)iTimeZoneMinutes * 60;

    time_t t = (time_t)unix_time;
    struct tm tm_val;
    rtc_gmtime((s64)t, &tm_val);

    s32 tz_h = iTimeZoneMinutes / 60;
    s32 tz_m = abs(iTimeZoneMinutes) % 60;

    sprintf(rtc_str(pszDateTime), "%s, %02d %s %04d %02d:%02d:%02d %c%02d%02d",
            s_dow_names[tm_val.tm_wday],
            tm_val.tm_mday,
            s_month_names[tm_val.tm_mon],
            tm_val.tm_year + 1900,
            tm_val.tm_hour,
            tm_val.tm_min,
            tm_val.tm_sec,
            iTimeZoneMinutes >= 0 ? '+' : '-',
            abs(tz_h), tz_m);

    return CELL_OK;
}

s32 cellRtcFormatRfc3339(char* pszDateTime, const CellRtcTick* pTick, s32 iTimeZoneMinutes)
{
    if (!pszDateTime || !pTick)
        return CELL_EINVAL;

    s64 unix_time = tick_to_time_t(rtc_tick_read(pTick));
    unix_time += (s64)iTimeZoneMinutes * 60;

    time_t t = (time_t)unix_time;
    struct tm tm_val;
    rtc_gmtime((s64)t, &tm_val);

    if (iTimeZoneMinutes == 0) {
        sprintf(rtc_str(pszDateTime), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                tm_val.tm_year + 1900,
                tm_val.tm_mon + 1,
                tm_val.tm_mday,
                tm_val.tm_hour,
                tm_val.tm_min,
                tm_val.tm_sec);
    } else {
        s32 tz_h = iTimeZoneMinutes / 60;
        s32 tz_m = abs(iTimeZoneMinutes) % 60;
        sprintf(rtc_str(pszDateTime), "%04d-%02d-%02dT%02d:%02d:%02d%c%02d:%02d",
                tm_val.tm_year + 1900,
                tm_val.tm_mon + 1,
                tm_val.tm_mday,
                tm_val.tm_hour,
                tm_val.tm_min,
                tm_val.tm_sec,
                iTimeZoneMinutes >= 0 ? '+' : '-',
                abs(tz_h), tz_m);
    }

    return CELL_OK;
}

s32 cellRtcGetDayOfWeek(s32 year, s32 month, s32 day)
{
    /* Tomohiko Sakamoto's algorithm */
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 1 || month > 12)
        return CELL_EINVAL;
    int y = year;
    if (month < 3) y -= 1;
    return (y + y/4 - y/100 + y/400 + t[month - 1] + day) % 7;
}

s32 cellRtcGetDaysInMonth(s32 year, s32 month)
{
    if (month < 1 || month > 12)
        return 0;

    if (month == 2 && is_leap_year(year))
        return 29;

    return s_days_in_month[month - 1];
}

s32 cellRtcSetTick(CellRtcDateTime* pDateTime, const CellRtcTick* pTick)
{
    if (!pDateTime || !pTick)
        return CELL_EINVAL;

    u64 tick = rtc_tick_read(pTick);
    u32 usec = (u32)(tick % USEC_PER_SEC);
    s64 unix_time = tick_to_time_t(tick);

    time_t t = (time_t)unix_time;
    struct tm tm_val;
    rtc_gmtime((s64)t, &tm_val);

    {
        CellRtcDateTime dt_s;
        tm_to_datetime(&tm_val, usec, &dt_s);
        rtc_dt_write(pDateTime, &dt_s);
    }
    return CELL_OK;
}

s32 cellRtcGetTick(const CellRtcDateTime* pDateTime, CellRtcTick* pTick)
{
    if (!pDateTime || !pTick)
        return CELL_EINVAL;

    CellRtcDateTime dt_g;
    rtc_dt_read(pDateTime, &dt_g);
    struct tm t = datetime_to_tm(&dt_g);
    const s64 tt = rtc_timegm(&t);

    rtc_tick_write(pTick, time_t_to_tick(tt) + dt_g.microsecond);
    return CELL_OK;
}
