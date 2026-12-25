/*
 * ps3recomp - Reader-writer lock syscalls (implementation)
 */

#include "sys_rwlock.h"
#include "sys_timer.h"   /* lv2_usec_deadline */
#include "../memory/vm.h"
#include <string.h>
#ifndef _WIN32
#include <time.h>
#endif

/* ---------------------------------------------------------------------------
 * Globals
 * -----------------------------------------------------------------------*/
sys_rwlock_info g_sys_rwlocks[SYS_RWLOCK_MAX];

#ifndef _WIN32
/* The write lock's owner, or 0. Only the owner ever writes it, and only
 * while it holds the lock, so a reader either sees its own id or somebody
 * else's -- never a stale "it is me". Acquire/release pair it with the
 * pthread lock itself so the id is published with the acquisition. */
static uint64_t rwlock_writer(const sys_rwlock_info* r)
{
    return __atomic_load_n(&r->writer_tid, __ATOMIC_ACQUIRE);
}

static void rwlock_set_writer(sys_rwlock_info* r, uint64_t tid)
{
    __atomic_store_n(&r->writer_tid, tid, __ATOMIC_RELEASE);
}
#endif

/* Two threads creating at once must not take the same slot. */
#ifdef _WIN32
static SRWLOCK s_table_lock = SRWLOCK_INIT;
static void table_lock(void)   { AcquireSRWLockExclusive(&s_table_lock); }
static void table_unlock(void) { ReleaseSRWLockExclusive(&s_table_lock); }
#else
static pthread_mutex_t s_table_lock = PTHREAD_MUTEX_INITIALIZER;
static void table_lock(void)   { pthread_mutex_lock(&s_table_lock); }
static void table_unlock(void) { pthread_mutex_unlock(&s_table_lock); }
#endif

static int try_read(sys_rwlock_info* r)
{
#ifdef _WIN32
    return TryAcquireSRWLockShared(&r->srw) != 0;
#else
    return pthread_rwlock_tryrdlock(&r->rwl) == 0;
#endif
}

static int try_write(sys_rwlock_info* r)
{
#ifdef _WIN32
    return TryAcquireSRWLockExclusive(&r->srw) != 0;
#else
    return pthread_rwlock_trywrlock(&r->rwl) == 0;
#endif
}

/* Take the lock with a timeout. Neither SRWLOCK nor every pthread has a timed acquire, so try until the deadline, as
 * sys_mutex_lock does: a successful try is the acquire, there is no signal to miss. Returns 0 when the time is up. */
static int timed_acquire(sys_rwlock_info* r, int (*try_lock)(sys_rwlock_info*), uint64_t timeout_us)
{
#ifdef _WIN32
    const int64_t deadline = lv2_usec_deadline(timeout_us);
    while (!try_lock(r)) {
        if (lv2_deadline_passed(deadline)) return 0;
        if (timeout_us < 1000) SwitchToThread();
        else                   Sleep(1);
    }
#else
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    while (!try_lock(r)) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        const int64_t us = (int64_t)(now.tv_sec - start.tv_sec) * 1000000 + (now.tv_nsec - start.tv_nsec) / 1000;
        if ((uint64_t)us >= timeout_us) return 0;
        const struct timespec nap = { 0, timeout_us < 1000 ? 20000 : 500000 };
        nanosleep(&nap, NULL);
    }
#endif
    return 1;
}

static void write_be32(uint32_t addr, uint32_t val)
{
    uint32_t* p = (uint32_t*)vm_to_host(addr);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
    val = ((val >> 24) & 0xFF) | ((val >> 8) & 0xFF00) |
          ((val <<  8) & 0xFF0000) | ((val << 24) & 0xFF000000u);
#endif
    *p = val;
}

/* ---------------------------------------------------------------------------
 * sys_rwlock_create
 *
 * r3 = pointer to receive rwlock ID (u32*)
 * r4 = pointer to attribute struct
 * -----------------------------------------------------------------------*/
int64_t sys_rwlock_create(ppu_context* ctx)
{
    uint32_t id_out_addr = LV2_ARG_PTR(ctx, 0);
    uint32_t attr_addr   = LV2_ARG_PTR(ctx, 1);

    table_lock();
    int slot = -1;
    for (int i = 0; i < SYS_RWLOCK_MAX; i++) {
        if (!g_sys_rwlocks[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        table_unlock();
        return (int64_t)(int32_t)CELL_EAGAIN;
    }

    sys_rwlock_info* r = &g_sys_rwlocks[slot];
    memset(r, 0, sizeof(*r));
    r->active = 1;

    if (attr_addr != 0) {
        uint8_t* attr_raw = (uint8_t*)vm_to_host(attr_addr);
        uint32_t proto_be;
        memcpy(&proto_be, attr_raw, 4);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
        proto_be = ((proto_be >> 24) & 0xFF) | ((proto_be >> 8) & 0xFF00) |
                   ((proto_be << 8) & 0xFF0000) | ((proto_be << 24) & 0xFF000000u);
#endif
        r->protocol = proto_be;
        memcpy(r->name, attr_raw + 8, 8);
    }

#ifdef _WIN32
    InitializeSRWLock(&r->srw);
    r->readers = 0;
    r->writer  = 0;
#else
    pthread_rwlock_init(&r->rwl, NULL);
    r->writer_tid = 0;
#endif

    uint32_t rwlock_id = (uint32_t)(slot + 1);
    if (id_out_addr != 0) {
        write_be32(id_out_addr, rwlock_id);
    }

    table_unlock();
    return CELL_OK;
}

int64_t sys_rwlock_destroy(ppu_context* ctx)
{
    uint32_t rwlock_id = LV2_ARG_U32(ctx, 0);

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    table_lock();
    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active) {
        table_unlock();
        return (int64_t)(int32_t)CELL_ESRCH;
    }

    /* lv2 refuses while a thread holds the lock. */
    if (!try_write(r)) {
        table_unlock();
        return (int64_t)(int32_t)CELL_EBUSY;
    }
    r->active = 0;
#ifdef _WIN32
    ReleaseSRWLockExclusive(&r->srw);   /* an SRWLOCK needs no destruction */
#else
    pthread_rwlock_unlock(&r->rwl);
    pthread_rwlock_destroy(&r->rwl);
#endif
    table_unlock();
    return CELL_OK;
}

int64_t sys_rwlock_rlock(ppu_context* ctx)
{
    uint32_t rwlock_id  = LV2_ARG_U32(ctx, 0);
    uint64_t timeout_us = LV2_ARG_U64(ctx, 1);     /* 0 = for ever */

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    if (timeout_us && !timed_acquire(r, try_read, timeout_us))
        return (int64_t)(int32_t)CELL_ETIMEDOUT;
#ifdef _WIN32
    if (!timeout_us) AcquireSRWLockShared(&r->srw);
    InterlockedIncrement(&r->readers);
#else
    if (!timeout_us) pthread_rwlock_rdlock(&r->rwl);
#endif

    return CELL_OK;
}

int64_t sys_rwlock_tryrlock(ppu_context* ctx)
{
    uint32_t rwlock_id = LV2_ARG_U32(ctx, 0);

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

#ifdef _WIN32
    if (!TryAcquireSRWLockShared(&r->srw))
        return (int64_t)(int32_t)CELL_EBUSY;
    InterlockedIncrement(&r->readers);
#else
    int rc = pthread_rwlock_tryrdlock(&r->rwl);
    if (rc != 0)
        return (int64_t)(int32_t)CELL_EBUSY;
#endif

    return CELL_OK;
}

int64_t sys_rwlock_runlock(ppu_context* ctx)
{
    uint32_t rwlock_id = LV2_ARG_U32(ctx, 0);

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

#ifdef _WIN32
    /* Releasing an SRWLOCK nobody holds shared corrupts it. */
    if (r->readers <= 0)
        return (int64_t)(int32_t)CELL_EPERM;
    InterlockedDecrement(&r->readers);
    ReleaseSRWLockShared(&r->srw);
#else
    pthread_rwlock_unlock(&r->rwl);
#endif

    return CELL_OK;
}

int64_t sys_rwlock_wlock(ppu_context* ctx)
{
    uint32_t rwlock_id  = LV2_ARG_U32(ctx, 0);
    uint64_t timeout_us = LV2_ARG_U64(ctx, 1);     /* 0 = for ever */

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

#ifdef _WIN32
    /* A thread that already holds the write lock re-acquiring it would deadlock
     * the (non-recursive) SRWLock. Real lv2 returns CELL_EDEADLK. */
    if (r->writer && r->writer_tid == ctx->thread_id)
        return (int64_t)(int32_t)CELL_EDEADLK;
    if (!timeout_us)
        AcquireSRWLockExclusive(&r->srw);
    else if (!timed_acquire(r, try_write, timeout_us))
        return (int64_t)(int32_t)CELL_ETIMEDOUT;
    InterlockedExchange(&r->writer, 1);
    r->writer_tid = ctx->thread_id;
#else
    /* pthread_rwlock_wrlock by the thread that already holds the lock is
     * undefined behaviour. Darwin's libpthread does not block or report it,
     * it returns 0, which is worse: the guest is told it took a second lock
     * level that no unlock will ever match. Answer EDEADLK before touching
     * the lock, as the Win32 branch does. */
    if (rwlock_writer(r) == ctx->thread_id)
        return (int64_t)(int32_t)CELL_EDEADLK;
    if (!timeout_us)
        pthread_rwlock_wrlock(&r->rwl);
    else if (!timed_acquire(r, try_write, timeout_us))
        return (int64_t)(int32_t)CELL_ETIMEDOUT;
    rwlock_set_writer(r, ctx->thread_id);
#endif

    return CELL_OK;
}

int64_t sys_rwlock_trywlock(ppu_context* ctx)
{
    uint32_t rwlock_id = LV2_ARG_U32(ctx, 0);

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

#ifdef _WIN32
    if (r->writer && r->writer_tid == ctx->thread_id)
        return (int64_t)(int32_t)CELL_EDEADLK;
    if (!TryAcquireSRWLockExclusive(&r->srw))
        return (int64_t)(int32_t)CELL_EBUSY;
    InterlockedExchange(&r->writer, 1);
    r->writer_tid = ctx->thread_id;
#else
    if (rwlock_writer(r) == ctx->thread_id)
        return (int64_t)(int32_t)CELL_EDEADLK;
    int rc = pthread_rwlock_trywrlock(&r->rwl);
    if (rc != 0)
        return (int64_t)(int32_t)CELL_EBUSY;
    rwlock_set_writer(r, ctx->thread_id);
#endif

    return CELL_OK;
}

int64_t sys_rwlock_wunlock(ppu_context* ctx)
{
    uint32_t rwlock_id = LV2_ARG_U32(ctx, 0);

    if (rwlock_id == 0 || rwlock_id > SYS_RWLOCK_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_rwlock_info* r = &g_sys_rwlocks[rwlock_id - 1];
    if (!r->active)
        return (int64_t)(int32_t)CELL_ESRCH;

#ifdef _WIN32
    /* Only the owning thread may write-unlock (releasing an SRWLock not held in
     * exclusive mode by this thread is UB). Real lv2 returns CELL_EPERM. */
    if (!r->writer || r->writer_tid != ctx->thread_id)
        return (int64_t)(int32_t)CELL_EPERM;
    r->writer_tid = 0;
    InterlockedExchange(&r->writer, 0);
    ReleaseSRWLockExclusive(&r->srw);
#else
    /* Same guard: pthread_rwlock_unlock does not distinguish a read unlock
     * from a write one, so without the owner check a stray wunlock releases
     * whatever the calling thread happens to hold, or somebody else's write
     * lock entirely. */
    if (rwlock_writer(r) != ctx->thread_id)
        return (int64_t)(int32_t)CELL_EPERM;
    rwlock_set_writer(r, 0);
    pthread_rwlock_unlock(&r->rwl);
#endif

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * Registration
 * -----------------------------------------------------------------------*/
void sys_rwlock_init(lv2_syscall_table* tbl)
{
    memset(g_sys_rwlocks, 0, sizeof(g_sys_rwlocks));

    lv2_syscall_register(tbl, SYS_RWLOCK_CREATE,   sys_rwlock_create);
    lv2_syscall_register(tbl, SYS_RWLOCK_DESTROY,  sys_rwlock_destroy);
    lv2_syscall_register(tbl, SYS_RWLOCK_RLOCK,    sys_rwlock_rlock);
    lv2_syscall_register(tbl, SYS_RWLOCK_TRYRLOCK, sys_rwlock_tryrlock);
    lv2_syscall_register(tbl, SYS_RWLOCK_RUNLOCK,  sys_rwlock_runlock);
    lv2_syscall_register(tbl, SYS_RWLOCK_WLOCK,    sys_rwlock_wlock);
    lv2_syscall_register(tbl, SYS_RWLOCK_TRYWLOCK, sys_rwlock_trywlock);
    lv2_syscall_register(tbl, SYS_RWLOCK_WUNLOCK,  sys_rwlock_wunlock);
}
