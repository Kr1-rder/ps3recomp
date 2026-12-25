/* lv2 timeouts and destroys that used to go wrong:
 *  - sys_rwlock_rlock / wlock ignored their timeout and waited for ever;
 *  - a timed sys_event_flag_wait started its whole timeout again on every set of other bits (Windows);
 *  - destroying an event flag, a semaphore or a held rwlock pulled it away from the threads on it: lv2 says EBUSY;
 *  - sys_timer_start refused a single shot (period 0) and ignored the base time, and a periodic timer drifted. */
#include "runtime/platform/win32_compat.h"
#include "runtime/syscalls/sys_event.h"
#include "runtime/syscalls/sys_rwlock.h"
#include "runtime/syscalls/sys_semaphore.h"
#include "runtime/syscalls/sys_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t* vm_base;

/* Paths of sys_event.c that are never taken here (as main.c has them). */
size_t spu_elf_image_size(const uint8_t* image, size_t max_avail) { (void)image; (void)max_avail; return 0; }
int spu_workload_dispatch_async(const uint8_t* image, uint32_t image_size, uint32_t args_ea)
{
    (void)image; (void)image_size; (void)args_ea;
    return 0;
}
void ppu_dump_guest_stack(ppu_context* ctx, const char* tag) { (void)ctx; (void)tag; }
unsigned long long ps3_qpc_us(void) { return lv2_system_time_us(); }     /* sys_timer_usleep's log line */

static int failures;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static int32_t call(int64_t (*f)(ppu_context*), uint64_t tid, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e)
{
    ppu_context ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.thread_id = tid;
    ctx.gpr[3] = a; ctx.gpr[4] = b; ctx.gpr[5] = c; ctx.gpr[6] = d; ctx.gpr[7] = e;
    return (int32_t)f(&ctx);
}
static uint64_t be_read(unsigned off, int bytes)
{
    uint64_t v = 0;
    for (int i = 0; i < bytes; i++) v = v << 8 | vm_base[off + i];
    return v;
}
#define ID(off) ((uint32_t)be_read((off), 4))
#define MS_SINCE(t0) ((long)((lv2_system_time_us() - (t0)) / 1000))

static uint32_t s_flag, s_sem;
static volatile LONG s_result;
static DWORD WINAPI wait_flag(LPVOID p)
{
    (void)p;
    s_result = call(sys_event_flag_wait, 2, s_flag, 0x2, SYS_EVENT_FLAG_WAIT_AND, 0, 200000);
    return 0;
}
static DWORD WINAPI wait_sem(LPVOID p)
{
    (void)p;
    s_result = call(sys_semaphore_wait, 2, s_sem, 0, 0, 0, 0);
    return 0;
}

int main(void)
{
    vm_base = calloc(1, 0x10000);

    /* rwlock */
    CHECK(call(sys_rwlock_create, 1, 0x100, 0, 0, 0, 0) == CELL_OK);
    const uint32_t rw = ID(0x100);
    CHECK(call(sys_rwlock_wlock, 1, rw, 0, 0, 0, 0) == CELL_OK);
    uint64_t t0 = lv2_system_time_us();
    CHECK(call(sys_rwlock_rlock, 2, rw, 50000, 0, 0, 0) == (int32_t)CELL_ETIMEDOUT);
    CHECK(call(sys_rwlock_wlock, 2, rw, 50000, 0, 0, 0) == (int32_t)CELL_ETIMEDOUT);
    CHECK(MS_SINCE(t0) >= 99 && MS_SINCE(t0) < 1000);
    CHECK(call(sys_rwlock_destroy, 1, rw, 0, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(call(sys_rwlock_wunlock, 1, rw, 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_rwlock_rlock, 2, rw, 50000, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_rwlock_destroy, 1, rw, 0, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(call(sys_rwlock_runlock, 2, rw, 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_rwlock_destroy, 1, rw, 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_rwlock_destroy, 1, rw, 0, 0, 0, 0) == (int32_t)CELL_ESRCH);

    /* event flag: sets of another bit every 10 ms must not stretch the 200 ms */
    CHECK(call(sys_event_flag_create, 1, 0x100, 0, 0, 0, 0) == CELL_OK);
    s_flag = ID(0x100);
    s_result = 1;
    t0 = lv2_system_time_us();
    HANDLE th = CreateThread(NULL, 0, wait_flag, NULL, 0, NULL);
    Sleep(50);
    CHECK(call(sys_event_flag_destroy, 1, s_flag, 0, 0, 0, 0) == (int32_t)CELL_EBUSY);
    while (s_result == 1 && MS_SINCE(t0) < 3000) { call(sys_event_flag_set, 1, s_flag, 0x1, 0, 0, 0); Sleep(10); }
    CHECK(s_result == (int32_t)CELL_ETIMEDOUT);
    CHECK(MS_SINCE(t0) < 1000);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    for (int i = 0; i < 3; i++) {       /* the slot is used again, clean */
        CHECK(call(sys_event_flag_destroy, 1, s_flag, 0, 0, 0, 0) == CELL_OK);
        CHECK(call(sys_event_flag_create, 1, 0x100, 0, 0x4, 0, 0) == CELL_OK);
        CHECK(ID(0x100) == s_flag);
        CHECK(call(sys_event_flag_trywait, 1, s_flag, 0x1, SYS_EVENT_FLAG_WAIT_OR, 0, 0) == (int32_t)CELL_EBUSY);
        CHECK(call(sys_event_flag_trywait, 1, s_flag, 0x4, SYS_EVENT_FLAG_WAIT_OR, 0, 0) == CELL_OK);
    }

    /* semaphore */
    CHECK(call(sys_semaphore_create, 1, 0x100, 0, 0, 0x7FFFFFFF, 0) == CELL_OK);
    s_sem = ID(0x100);
    s_result = 1;
    th = CreateThread(NULL, 0, wait_sem, NULL, 0, NULL);
    Sleep(50);
    CHECK(call(sys_semaphore_destroy, 1, s_sem, 0, 0, 0, 0) == (int32_t)CELL_EBUSY);
    CHECK(call(sys_semaphore_post, 1, s_sem, 1, 0, 0, 0) == CELL_OK);
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
    CHECK(s_result == CELL_OK);
    CHECK(call(sys_semaphore_post, 1, s_sem, 0x7FFFFFFF, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_semaphore_post, 1, s_sem, 0x7FFFFFFF, 0, 0, 0) == (int32_t)CELL_EBUSY);   /* no signed overflow */
    CHECK(call(sys_semaphore_destroy, 1, s_sem, 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_semaphore_create, 1, 0x100, 0, 1, 1, 0) == CELL_OK);
    CHECK(call(sys_semaphore_trywait, 1, ID(0x100), 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_semaphore_trywait, 1, ID(0x100), 0, 0, 0, 0) == (int32_t)CELL_EBUSY);

    /* timers */
    CHECK(call(sys_event_queue_create, 1, 0x100, 0, 0, 100, 0) == CELL_OK);
    const uint32_t q = ID(0x100);
    CHECK(call(sys_timer_create, 1, 0x100, 0, 0, 0, 0) == CELL_OK);
    const uint32_t tm = ID(0x100);
    CHECK(call(sys_timer_connect_event_queue, 1, tm, q, 7, 8, 9) == CELL_OK);
    CHECK(call(sys_timer_start, 1, tm, 0, 0, 0, 0) == (int32_t)CELL_EINVAL);
    Sleep(2);
    CHECK(call(sys_timer_start, 1, tm, 1, 0, 0, 0) == (int32_t)CELL_ETIMEDOUT);
    for (int i = 0; i < 2; i++) {       /* a single shot, twice: it can be started again once it has run */
        const uint64_t when = lv2_system_time_us() + 30000;
        CHECK(call(sys_timer_start, 1, tm, when, 0, 0, 0) == CELL_OK);
        CHECK(call(sys_event_queue_receive, 1, q, 0x200, 2000000, 0, 0) == CELL_OK);
        CHECK(be_read(0x218, 8) == when && lv2_system_time_us() >= when);
        CHECK(call(sys_event_queue_receive, 1, q, 0x200, 60000, 0, 0) == (int32_t)CELL_ETIMEDOUT);
    }
    t0 = lv2_system_time_us();
    CHECK(call(sys_timer_start, 1, tm, 0, 5333, 0, 0) == CELL_OK);
    uint64_t first = 0, last = 0;
    for (int i = 0; i < 60; i++) {
        CHECK(call(sys_event_queue_receive, 1, q, 0x200, 2000000, 0, 0) == CELL_OK);
        last = be_read(0x218, 8);
        if (!i) first = last;
    }
    const uint64_t took = lv2_system_time_us() - t0;
    CHECK(last - first == 59 * 5333 || took > 400000);     /* on its grid, unless this host stalled */
    CHECK(took >= 60 * 5333);
    fprintf(stderr, "60 periods of 5333 us (319980 us) took %llu us\n", (unsigned long long)took);
    CHECK(call(sys_timer_stop, 1, tm, 0, 0, 0, 0) == CELL_OK);
    CHECK(call(sys_timer_destroy, 1, tm, 0, 0, 0, 0) == CELL_OK);

    printf(failures ? "FAIL: %d check(s)\n" : "PASS: lv2 timeouts, busy destroys and timers\n", failures);
    return failures != 0;
}
