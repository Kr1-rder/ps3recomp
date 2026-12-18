/*
 * cellSpursJoinTask2 / cellSpursTryJoinTask2 / cellSpursDestroyTaskset2's wait
 * (libs/spurs/spurs_taskset.c) against the runtime's task-exit record
 * (runtime/spu/spu_workload.c, spu_taskset2_set_exit).
 *
 * The imports were unregistered, so a join answered CELL_OK at once with no
 * exit code written, whether the task had finished or not (God of War:
 * Ascension calls JoinTask2 dozens of times at boot). Now: the SDK's argument
 * errors, SRCH for an id with no task or one joined already, BUSY from the try
 * form while the task runs, and a join that returns once the task exits, with
 * the exit code written big-endian and the entry marked joined.
 *
 * Build (as test_spurs_taskset_bits_atomic.c):
 *   cc -std=gnu17 -I include -I runtime/spu -I runtime/platform \
 *      -o /tmp/test_spurs_join_task2 \
 *      runtime/spu/tests/test_spurs_join_task2.c libs/spurs/spurs_taskset.c \
 *      runtime/spu/spu_drain.c runtime/spu/spu_lockstep.c \
 *      runtime/spu/spu_coherency.c runtime/spu/spu_workload.c \
 *      runtime/spu/spurs_policy.c runtime/spu/spurs_job.c \
 *      runtime/spu/spu_tsp_weak.c runtime/spu/spu_vm_pagemap.c \
 *      runtime/spu/spurs_policy_blob_weak.c runtime/spu/spu_interp.c \
 *      runtime/platform/win32_compat.c -lpthread -lm
 *
 * Exit code: 0 if all passed, 1 if any failed.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static uint8_t g_guest_mem[1u << 20];
uint8_t* vm_base = g_guest_mem;
uint32_t ppu_vm_size = 0;

#include "../spu_channels.c"

/* The runtime beyond the SPU layer, stubbed as in test_spu_mfc_slots.c. None
 * of it is on the path this test drives. */
void ppu_resv_break_store(uint64_t ea)                 { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w)
{
    (void)a; (void)v; (void)w;
}
unsigned long long ps3_ms_now(void)                    { return 0; }
uint32_t g_ww_lo = 0xFFFFFFFFu, g_ww_hi = 0;
int      g_resv_store_active = 0;
uint32_t g_barrier_sync_watch = 0;

void (*g_spurs_kernel_hook)(uint32_t) = 0;
uint32_t g_ydkj_spurs_ctx_ea = 0;
uint32_t g_ydkj_real_spurs_ea = 0;
uint32_t g_ydkj_real_taskset_ea = 0;
uint32_t g_ydkj_real_taskid = 0;
void spurs_ef_set_from_spu(uint32_t ea, uint16_t bits) { (void)ea; (void)bits; }
void ydkj_wake_all_event_flags(void)                   { }
void spurs_pm_build_context(spu_context* c, uint32_t a, uint32_t b, uint32_t d)
{
    (void)c; (void)a; (void)b; (void)d;
}
uint32_t g_spu_image_src_ea, g_spu_image_ls_start, g_spu_image_span;
void spu_thread_publish_ctx(uint32_t tid, void* ctx) { (void)tid; (void)ctx; }

/* libs/spurs/spurs_taskset.c (its header's PM prototypes clash with the stubs above). */
void     spurs_taskset_add_task(uint32_t taskset_ea, uint32_t taskId, uint64_t elf_ea, uint64_t context,
                                const uint32_t arg[4], const uint32_t ls_pattern[4]);
uint32_t spurs_taskset_take_slot(uint32_t taskset_ea, uint32_t max_tasks);
void     spurs_taskset_bitset_update(uint32_t bitset_ea, uint32_t taskId, int set);
int32_t  spurs_taskset2_join(uint32_t taskset_ea, uint32_t task, uint32_t exit_code_ea,
                             int is_v2, int wait, uint32_t timeout_ms);
int      spurs_taskset_wait_idle(uint32_t taskset_ea, uint32_t timeout_ms);
uint32_t spurs_join2_timeout_ms(void);
/* runtime/spu/spu_workload.c */
void spu_taskset2_register(uint32_t ea);
int  spu_taskset2_registered(uint32_t ea);
void spu_taskset2_set_exit(uint32_t taskset_ea, uint32_t task, int exited, uint32_t code);

static int g_pass, g_fail;
#define CHECK_EQ_U32(actual, expected) do {                                       \
    uint32_t _a = (uint32_t)(actual), _e = (uint32_t)(expected);                  \
    if (_a == _e) g_pass++;                                                       \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s = 0x%08X, expected 0x%08X\n", \
                             __FILE__, __LINE__, #actual, _a, _e); }              \
} while (0)

enum {
    E_SRCH  = 0x80410905u, E_BUSY = 0x8041090Au, E_INVAL = 0x80410902u,
    E_ALIGN = 0x80410910u, E_NULL = 0x80410911u,
};
#define TS     0x00030000u          /* a Taskset2, 128-byte aligned */
#define TS_V1  0x00038000u          /* a taskset the runtime does not know as a Taskset2 */
#define OUT    0x00010000u          /* s32 exitCode */

static uint32_t rd_be32(uint32_t ea)
{
    const uint8_t* p = g_guest_mem + ea;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* As cellSpursCreateTask: an id taken, its entry fresh, the task enabled. */
static uint32_t create_task(void)
{
    uint32_t id = spurs_taskset_take_slot(TS, 128);
    spu_taskset2_set_exit(TS, id, 0, 0);
    spurs_taskset_add_task(TS, id, 0x00040000u, 0, NULL, NULL);
    return id;
}

/* As the runtime's task exit: the entry first, then the bits. */
static void exit_task(uint32_t id, uint32_t code)
{
    spu_taskset2_set_exit(TS, id, 1, code);
    spurs_taskset_bitset_update(TS + 0x10, id, 0);
    spurs_taskset_bitset_update(TS + 0x30, id, 0);
}

static void* exit_later(void* arg)
{
    struct timespec ts = { 0, 150 * 1000000L };
    nanosleep(&ts, NULL);
    exit_task((uint32_t)(uintptr_t)arg, 0xFFFFFFF6u);   /* exit code -10 */
    return NULL;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(void)
{
    spu_taskset2_register(TS);
    CHECK_EQ_U32(spu_taskset2_registered(TS), 1);
    CHECK_EQ_U32(spu_taskset2_registered(TS_V1), 0);

    /* Argument errors, in the SDK's order. */
    CHECK_EQ_U32(spurs_taskset2_join(0, 0, OUT, 1, 1, 0), E_NULL);
    CHECK_EQ_U32(spurs_taskset2_join(TS + 0x40, 0, OUT, 1, 1, 0), E_ALIGN);
    CHECK_EQ_U32(spurs_taskset2_join(TS, 128, OUT, 1, 1, 0), E_INVAL);
    /* A taskset not tracked as a Taskset2 (e.g. past the register table):
     * CELL_OK at once with nothing written, as before the import existed --
     * not SRCH, which would fail a join the PS3 completes. */
    g_guest_mem[OUT] = 0x33; g_guest_mem[OUT + 1] = 0x33; g_guest_mem[OUT + 2] = 0x33; g_guest_mem[OUT + 3] = 0x33;
    CHECK_EQ_U32(spurs_taskset2_join(TS_V1, 0, OUT, 0, 1, 0), 0);
    CHECK_EQ_U32(spurs_taskset2_join(TS_V1, 0, OUT, 0, 0, 0), 0);
    CHECK_EQ_U32(rd_be32(OUT), 0x33333333u);

    /* No task by that id. */
    CHECK_EQ_U32(spurs_taskset2_join(TS, 5, OUT, 1, 1, 0), E_SRCH);
    CHECK_EQ_U32(spurs_taskset2_join(TS, 5, OUT, 1, 0, 0), E_SRCH);

    /* A running task: the try form is BUSY and writes nothing. */
    uint32_t a = create_task();
    CHECK_EQ_U32(a, 0);
    g_guest_mem[OUT] = 0xAA; g_guest_mem[OUT + 1] = 0xAA; g_guest_mem[OUT + 2] = 0xAA; g_guest_mem[OUT + 3] = 0xAA;
    CHECK_EQ_U32(spurs_taskset2_join(TS, a, OUT, 1, 0, 0), E_BUSY);
    CHECK_EQ_U32(rd_be32(OUT), 0xAAAAAAAAu);

    /* It exits: the try form joins it and writes the exit code. */
    exit_task(a, 7);
    CHECK_EQ_U32(spurs_taskset2_join(TS, a, OUT, 1, 0, 0), 0);
    CHECK_EQ_U32(rd_be32(OUT), 7);
    CHECK_EQ_U32(g_guest_mem[TS + 0x1980 + 16 * a + 15] & 0x0F, 4);   /* joined */
    /* A second join of the same task finds none. */
    CHECK_EQ_U32(spurs_taskset2_join(TS, a, OUT, 1, 1, 0), E_SRCH);

    /* The blocking form waits for the exit (here 150 ms away on another thread). */
    uint32_t b = create_task();
    CHECK_EQ_U32(b, 0);            /* the id is reused once its task exited */
    pthread_t t;
    pthread_create(&t, NULL, exit_later, (void*)(uintptr_t)b);
    int64_t t0 = now_ms();
    CHECK_EQ_U32(spurs_taskset2_join(TS, b, OUT, 1, 1, 0), 0);
    int64_t waited = now_ms() - t0;
    pthread_join(t, NULL);
    CHECK_EQ_U32(waited >= 100, 1);
    CHECK_EQ_U32(rd_be32(OUT), 0xFFFFFFF6u);

    /* A null exitCode is allowed: joined, nothing written. */
    uint32_t c = create_task();
    exit_task(c, 3);
    CHECK_EQ_U32(spurs_taskset2_join(TS, c, 0, 1, 1, 0), 0);
    CHECK_EQ_U32(spurs_taskset2_join(TS, c, 0, 1, 0, 0), E_SRCH);

    /* A task the runtime never sees exit: the bounded wait gives up with
     * CELL_OK and leaves *exitCode as it was (the pre-implementation answer). */
    uint32_t d = create_task();
    g_guest_mem[OUT] = 0x55; g_guest_mem[OUT + 1] = 0x55; g_guest_mem[OUT + 2] = 0x55; g_guest_mem[OUT + 3] = 0x55;
    t0 = now_ms();
    CHECK_EQ_U32(spurs_taskset2_join(TS, d, OUT, 1, 1, 50), 0);
    CHECK_EQ_U32(now_ms() - t0 >= 50, 1);
    CHECK_EQ_U32(rd_be32(OUT), 0x55555555u);

    /* DestroyTaskset2's wait: busy while d is enabled, idle once it exits. */
    CHECK_EQ_U32((uint32_t)spurs_taskset_wait_idle(TS, 30), 0xFFFFFFFFu);
    exit_task(d, 0);
    CHECK_EQ_U32((uint32_t)spurs_taskset_wait_idle(TS, 30), 0);

    /* The timeout knob. */
    unsetenv("PS3_SPURS_JOIN2_TIMEOUT_MS");
    CHECK_EQ_U32(spurs_join2_timeout_ms(), 1000);
    setenv("PS3_SPURS_JOIN2_TIMEOUT_MS", "0", 1);
    CHECK_EQ_U32(spurs_join2_timeout_ms(), 0);

    printf("test_spurs_join_task2: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
