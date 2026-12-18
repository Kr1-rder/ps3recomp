/* spurs_taskset.c -- build the real CellSpursTaskset shared-memory layout (Option B,
 * phase B2). These functions write the BE structures that the reimplemented PM (B3)
 * and the real lifted leaf task read. ALL writes go through the byte-swapping
 * vm_write32/vm_write64 accessors (see the BIG-ENDIAN WARNING in spurs_taskset.h);
 * no native struct writes. Layout cross-referenced vs RPCS3 cellSpurs.h.
 *
 * Pure layout builders -- unit-tested in tests/test_spurs_taskset_main.c. cellSpurs.c
 * (the PPU create path) and the PM dispatcher call these.
 */
#include "spurs_taskset.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

/* Initialize a fresh taskset: clear all task bitsets and write the header fields.
 * spurs_ea = the CellSpurs object EA; args = taskset args doubleword; wid = workload
 * id; size = taskset size; evf1/evf2 = attached event-flag ids (0 if none). */
void spurs_taskset_init(uint32_t taskset_ea, uint32_t spurs_ea, uint64_t args,
                        uint32_t wid, uint32_t size, uint32_t evf1, uint32_t evf2)
{
    /* clear running/ready/pending_ready/enabled/signalled/waiting (each 16 bytes) */
    for (uint32_t off = CSTS_RUNNING; off <= CSTS_WAITING; off += 0x10) {
        vm_write64(taskset_ea + off + 0, 0);
        vm_write64(taskset_ea + off + 8, 0);
    }
    vm_write64(taskset_ea + CSTS_SPURS, (uint64_t)spurs_ea); /* CellSpurs* (be u64) */
    vm_write64(taskset_ea + CSTS_ARGS,  args);
    vm_write32(taskset_ea + CSTS_WID,   wid);
    vm_write64(taskset_ea + CSTS_X78,   0);                  /* on-exit handler EA */
    vm_write32(taskset_ea + CSTS_SIZE_FIELD,     size);
    vm_write32(taskset_ea + CSTS_EVENT_FLAG_ID1, evf1);
    vm_write32(taskset_ea + CSTS_EVENT_FLAG_ID2, evf2);
}

/* Set or clear one task's bit in a taskset bitset (ready/pending/enabled at +0x10/+0x20/+0x30) from a host thread.
 *
 * These bitsets share the taskset's first 128-byte line with the SPU task library, which updates them with
 * GETLLAR/PUTLLC, and with the host's task exit (spu_taskset_task_exited). spurs_bitset_set/_clear read the word
 * with vm_read32 outside the lock-line lock and write it back with vm_write32, so a change committed between the
 * two was undone. Do the read-modify-write on the raw guest bytes under the lock-line lock (vm_write32 takes that
 * lock itself when the line is reserved, and it does not nest), then drop every reservation on the line. */
void spurs_taskset_bitset_update(uint32_t bitset_ea, uint32_t taskId, int set)
{
    extern void spu_lockline_lock(void); extern void spu_lockline_unlock(void);
    extern void spu_coh_notify_write(uint32_t);
    extern uint8_t* vm_base;
    uint8_t* p = vm_base + bitset_ea + taskId / 8;
    const uint8_t m = (uint8_t)(0x80u >> (taskId % 8));
    spu_lockline_lock();
    if (set) *p |= m; else *p &= (uint8_t)~m;
    spu_coh_notify_write(bitset_ea);
    spu_lockline_unlock();
}

/* Take the lowest free task id of a taskset: find the first clear bit of the enabled bitset and set it, as one
 * step under the lock-line lock, so a task exit clearing its bit at the same time is never undone and two callers
 * never get the same id. Returns `max_tasks` when every id is taken. */
uint32_t spurs_taskset_take_slot(uint32_t taskset_ea, uint32_t max_tasks)
{
    extern void spu_lockline_lock(void); extern void spu_lockline_unlock(void);
    extern void spu_coh_notify_write(uint32_t);
    extern uint8_t* vm_base;
    uint8_t* en = vm_base + taskset_ea + CSTS_ENABLED;
    uint32_t slot = max_tasks;
    spu_lockline_lock();
    for (uint32_t t = 0; t < max_tasks; t++) {
        const uint8_t m = (uint8_t)(0x80u >> (t % 8));
        if (!(en[t / 8] & m)) { en[t / 8] |= m; slot = t; break; }
    }
    if (slot < max_tasks) spu_coh_notify_write(taskset_ea + CSTS_ENABLED);
    spu_lockline_unlock();
    return slot;
}

/* Register a task: write task_info[taskId] (args/elf/context/ls_pattern) and mark the
 * task enabled + ready so the PM's SELECT_TASK picks it. arg/ls_pattern may be NULL. */
void spurs_taskset_add_task(uint32_t taskset_ea, uint32_t taskId, uint64_t elf_ea,
                            uint64_t context, const uint32_t arg[4],
                            const uint32_t ls_pattern[4])
{
    uint32_t ti = spurs_taskset_taskinfo_ea(taskset_ea, taskId);
    for (int i = 0; i < 4; i++) vm_write32(ti + TI_ARGS + i * 4, arg ? arg[i] : 0);
    vm_write64(ti + TI_ELF, elf_ea);
    vm_write64(ti + TI_CONTEXT, context);
    for (int i = 0; i < 4; i++)
        vm_write32(ti + TI_LS_PATTERN + i * 4, ls_pattern ? ls_pattern[i] : 0);
    spurs_taskset_bitset_update(taskset_ea + CSTS_ENABLED, taskId, 1);
    spurs_taskset_bitset_update(taskset_ea + CSTS_READY,   taskId, 1);
}

/* Set the taskset's on-task-exit handler EA (CellSpursTaskset.x78). */
void spurs_taskset_set_exit_handler(uint32_t taskset_ea, uint64_t handler_ea)
{
    vm_write64(taskset_ea + CSTS_X78, handler_ea);
}

/* ---- cellSpursJoinTask2 / cellSpursTryJoinTask2 --------------------------
 *
 * A CellSpursTaskset2 keeps task_exit_code[128] at +0x1980, 16 bytes a task
 * (runtime/spu/spu_workload.c spu_taskset2_set_exit writes it on task exit):
 * the exit code at +8, byte 14 0 for a live entry, and the state in the low
 * nibble of byte 15 -- 2 once the task has exited, 4 once it was joined. The
 * SPU-side join of libsre reads the same entry, so the PPU join does too.
 *
 * One look, under the lock the exit writes the entry with. The enabled bit is
 * read BEFORE the entry: a task exit writes the entry and only then clears the
 * bit, so "enabled, not exited" read in this order is a task still running and
 * "not enabled, not exited" is no task at all, never a task that exited between
 * the two reads. */
int spurs_taskset2_join_poll(uint32_t taskset_ea, uint32_t task, uint32_t* exit_code)
{
    extern uint8_t* vm_base;
    if (task >= 128) return SPURS_JOIN2_NO_TASK;
    const uint8_t m = (uint8_t)(0x80u >> (task % 8));
    const int enabled = (vm_base[taskset_ea + CSTS_ENABLED + task / 8] & m) != 0;
    const uint32_t ea = taskset_ea + CSTS2_EXIT_CODE + 16u * task;
    uint8_t* e = vm_base + ea;
    int r;
    spu_lockline_lock_ea(ea, 16u);
    if (e[14]) {
        r = SPURS_JOIN2_NO_TASK;
    } else if ((e[15] & 0x0Fu) == 2u) {
        if (exit_code)
            *exit_code = ((uint32_t)e[8] << 24) | ((uint32_t)e[9] << 16) |
                         ((uint32_t)e[10] << 8) | e[11];
        e[15] = (uint8_t)((e[15] & 0xF0u) | 4u);   /* exited -> joined */
        spu_coh_notify_write(ea);
        r = SPURS_JOIN2_JOINED;
    } else if ((e[15] & 0x0Fu) == 4u) {
        r = SPURS_JOIN2_NO_TASK;                   /* joined already */
    } else {
        r = enabled ? SPURS_JOIN2_BUSY : SPURS_JOIN2_NO_TASK;
    }
    spu_lockline_unlock_ea(ea, 16u);
    return r;
}

static void spurs_join2_nap(void)
{
#ifdef _WIN32
    Sleep(1);
#else
    struct timespec ts = { 0, 200 * 1000 };
    nanosleep(&ts, NULL);
#endif
}

static uint64_t spurs_join2_now_ms(void)
{
#ifdef _WIN32
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

/* How long cellSpursJoinTask2 and cellSpursDestroyTaskset2 wait for a task
 * before giving up. On a PS3 the wait has no end; here a task whose exit the
 * runtime does not see (an exit path it does not model) would hang the caller
 * forever, where before these imports were implemented the call returned at
 * once. So the wait is bounded, 1 s unless PS3_SPURS_JOIN2_TIMEOUT_MS says
 * otherwise (0: wait for ever, as the PS3 does), and running out is logged. */
uint32_t spurs_join2_timeout_ms(void)
{
    const char* s = getenv("PS3_SPURS_JOIN2_TIMEOUT_MS");
    if (s && *s) return (uint32_t)strtoul(s, NULL, 0);
    return 1000u;
}

/* cellSpursJoinTask2 (wait != 0) and cellSpursTryJoinTask2 (wait == 0):
 * (CellSpursTaskset2* taskset, CellSpursTaskId id, s32* exitCode).
 *
 * NULL_POINTER for no taskset, ALIGN for one not 128-byte aligned, INVAL for an
 * id past 127, SRCH for an id with no task (never created, or joined already)
 * or a taskset that is not a Taskset2 the runtime created, BUSY from the try
 * form while the task runs. A join writes the task's exit code to *exitCode
 * (big-endian s32, skipped for a null exitCode) and marks the entry joined.
 *
 * `is_v2` says whether the runtime created taskset_ea as a Taskset2 (only those
 * have the exit-code array); `timeout_ms` bounds the wait, 0 for none. Running
 * out returns CELL_OK with *exitCode untouched -- what the import did before it
 * was implemented -- after a log line naming the task. */
int32_t spurs_taskset2_join(uint32_t taskset_ea, uint32_t task, uint32_t exit_code_ea,
                            int is_v2, int wait, uint32_t timeout_ms)
{
    if (!taskset_ea)            return (int32_t)0x80410911u;   /* NULL_POINTER */
    if (taskset_ea & 0x7Fu)     return (int32_t)0x80410910u;   /* ALIGN */
    if (task >= 128)            return (int32_t)0x80410902u;   /* INVAL */
    if (!is_v2) {
        /* Not a Taskset2 the runtime tracks: most likely one past
         * spu_taskset2_register's table (it is never shrunk), whose exits are
         * not recorded. SRCH there would fail a join the PS3 completes, so
         * answer what the import did before it was implemented: CELL_OK, no
         * wait, nothing written. */
        static int said;
        if (!said) {
            said = 1;
            fprintf(stderr, "[cellSpurs] JoinTask2(taskset=0x%08X id=%u): not a tracked Taskset2; "
                            "CELL_OK without waiting\n", taskset_ea, task);
        }
        return 0;
    }
    const uint64_t t0 = spurs_join2_now_ms();
    int warned = 0;
    for (;;) {
        uint32_t code = 0;
        const int r = spurs_taskset2_join_poll(taskset_ea, task, &code);
        if (r == SPURS_JOIN2_JOINED) {
            if (exit_code_ea) vm_write32(exit_code_ea, code);
            return 0;
        }
        if (r == SPURS_JOIN2_NO_TASK) return (int32_t)0x80410905u;   /* SRCH */
        if (!wait)                    return (int32_t)0x8041090Au;   /* BUSY */
        const uint64_t waited = spurs_join2_now_ms() - t0;
        if (timeout_ms && waited >= timeout_ms) {
            fprintf(stderr, "[cellSpurs] JoinTask2(taskset=0x%08X id=%u): the task has not exited after %u ms; "
                            "returning CELL_OK without an exit code (PS3_SPURS_JOIN2_TIMEOUT_MS=0 waits for ever)\n",
                    taskset_ea, task, timeout_ms);
            return 0;
        }
        if (!warned && waited >= 2000) {
            warned = 1;
            fprintf(stderr, "[cellSpurs] JoinTask2(taskset=0x%08X id=%u): still waiting for the task after 2 s\n",
                    taskset_ea, task);
        }
        spurs_join2_nap();
    }
}

/* Whether any task of the taskset is still enabled (created and not exited). */
int spurs_taskset_any_enabled(uint32_t taskset_ea)
{
    for (uint32_t o = 0; o < 16; o += 4)
        if (vm_read32(taskset_ea + CSTS_ENABLED + o)) return 1;
    return 0;
}

/* The wait part of cellSpursDestroyTaskset2: until no task of the taskset is
 * enabled, bounded like the join. 0 when they all exited, -1 on timeout. */
int spurs_taskset_wait_idle(uint32_t taskset_ea, uint32_t timeout_ms)
{
    const uint64_t t0 = spurs_join2_now_ms();
    while (spurs_taskset_any_enabled(taskset_ea)) {
        if (timeout_ms && spurs_join2_now_ms() - t0 >= timeout_ms) return -1;
        spurs_join2_nap();
    }
    return 0;
}
