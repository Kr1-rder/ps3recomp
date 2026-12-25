/* cellRtc's dates over the whole range of a tick, and the local time offset in summer.
 *
 *   cc -std=gnu17 -I include -o test_rtc_dates libs/system/tests/test_rtc_dates.c
 */
#include "../cellRtc.c"
#include <assert.h>

uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_lockline_lock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }

static u64 tick_of(int y, int mo, int d, int h, int mi, int s)
{
    CellRtcDateTime dt = { (u16)y, (u16)mo, (u16)d, (u16)h, (u16)mi, (u16)s, 0 };
    CellRtcTick t;
    assert(cellRtcGetTick(&dt, &t) == CELL_OK);
    return t.tick;
}

int main(void)
{
    /* every day from year 1 to 9999: one after the other, there and back, with the weekday to match */
    assert(tick_of(1, 1, 1, 0, 0, 0) == 0);
    u64 want = 0;
    int dow = 1;                                    /* 0001-01-01 was a Monday */
    for (int y = 1; y <= 9999; y++)
        for (int m = 1; m <= 12; m++)
            for (int d = 1; d <= cellRtcGetDaysInMonth(y, m); d++) {
                CellRtcTick t = { tick_of(y, m, d, 13, 14, 15) };
                assert(t.tick == want + (13ull * 3600 + 14 * 60 + 15) * USEC_PER_SEC);
                CellRtcDateTime dt;
                assert(cellRtcSetTick(&dt, &t) == CELL_OK);
                assert(dt.year == y && dt.month == m && dt.day == d && dt.hour == 13 && dt.minute == 14 && dt.second == 15);
                assert(cellRtcGetDayOfWeek(y, m, d) == dow);
                dow = (dow + 1) % 7;
                want += 86400 * USEC_PER_SEC;
            }
    assert(cellRtcGetDayOfWeek(2026, 0, 1) < 0 && cellRtcGetDayOfWeek(2026, 13, 1) < 0);

    char s[64];
    CellRtcTick t = { tick_of(1, 1, 1, 0, 0, 0) };
    assert(cellRtcFormatRfc2822(s, &t, 0) == CELL_OK && !strcmp(s, "Mon, 01 Jan 0001 00:00:00 +0000"));
    t.tick = tick_of(2026, 12, 23, 22, 30, 0);
    assert(cellRtcFormatRfc2822(s, &t, 480) == CELL_OK && !strcmp(s, "Thu, 24 Dec 2026 06:30:00 +0800"));
    assert(cellRtcFormatRfc3339(s, &t, -90) == CELL_OK && !strcmp(s, "2026-12-23T21:00:00-01:30"));

#ifndef _WIN32
    /* a zone that is on summer time all year round, one hour ahead of UTC: local is UTC + 1 h */
    setenv("TZ", "AAA0BBB,0/0,J365/25", 1);
    tzset();
    CellRtcTick utc = { t.tick }, local, back;
    assert(cellRtcConvertUtcToLocalTime(&utc, &local) == CELL_OK);
    assert(local.tick - utc.tick == 3600 * USEC_PER_SEC);
    assert(cellRtcConvertLocalTimeToUtc(&local, &back) == CELL_OK && back.tick == utc.tick);
#endif
    puts("cellRtc dates and local time: ok");
    return 0;
}
