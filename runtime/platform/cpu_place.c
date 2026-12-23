/* See ps3emu/cpu_place.h. */
#include "ps3emu/cpu_place.h"

unsigned ps3_fast_cores_pick(const uint32_t* id, const uint8_t* cls, unsigned n, unsigned min_fast, uint32_t* out)
{
    uint8_t lo = 255, hi = 0;
    unsigned k = 0;
    for (unsigned i = 0; i < n; i++) {
        if (cls[i] < lo) lo = cls[i];
        if (cls[i] > hi) hi = cls[i];
    }
    if (!n || lo == hi) return 0;
    for (unsigned i = 0; i < n; i++)
        if (cls[i] == hi) out[k++] = id[i];
    return k >= min_fast ? k : 0;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "ps3emu/ps3_settings.h"

enum { MAX_CPUS = 256, MAX_THREADS = 8, MAX_SPU = 16, MIN_FAST = 4 };   /* three threads, and a logical processor to spare */

typedef BOOL (WINAPI *get_sets_fn)(void*, ULONG, PULONG, HANDLE, ULONG);
typedef BOOL (WINAPI *set_sets_fn)(HANDLE, const ULONG*, ULONG);

static SRWLOCK s_lock = SRWLOCK_INIT;
static HANDLE s_thread[MAX_THREADS];
static unsigned s_nthreads;
static uint32_t s_fast[MAX_CPUS];
static unsigned s_nfast;
static set_sets_fn s_set;
static int s_on = -1;        /* -1: not looked at yet */
static HANDLE s_spu[MAX_SPU];
static unsigned s_nspu;
static int s_spu_on;

/* Under the lock: the setting and the CPU, once. */
static void init_locked(void)
{
    if (s_on >= 0) return;
    s_on = ps3_settings_bool("system", "fast_cores", "PS3_FAST_CORES", 0) != 0;
    s_spu_on = ps3_settings_bool("system", "spu_fast_cores", "PS3_SPU_FAST_CORES", 0) != 0;
    HMODULE k = GetModuleHandleA("kernel32.dll");
    get_sets_fn get = k ? (get_sets_fn)(void*)GetProcAddress(k, "GetSystemCpuSetInformation") : NULL;
    s_set = k ? (set_sets_fn)(void*)GetProcAddress(k, "SetThreadSelectedCpuSets") : NULL;
    ULONG len = 0;
    if (!get || !s_set) return;
    get(NULL, 0, &len, GetCurrentProcess(), 0);
    unsigned char* b = len ? (unsigned char*)malloc(len) : NULL;
    if (!b) return;
    static uint32_t id[MAX_CPUS];
    static uint8_t cls[MAX_CPUS];
    unsigned n = 0;
    if (get(b, len, &len, GetCurrentProcess(), 0)) {
        for (ULONG at = 0; at + sizeof(SYSTEM_CPU_SET_INFORMATION) <= len && n < MAX_CPUS; ) {
            const SYSTEM_CPU_SET_INFORMATION* e = (const SYSTEM_CPU_SET_INFORMATION*)(b + at);
            if (!e->Size) break;
            if (e->Type == CpuSetInformation) {
                id[n] = e->CpuSet.Id;
                cls[n++] = e->CpuSet.EfficiencyClass;
            }
            at += e->Size;
        }
    }
    free(b);
    s_nfast = ps3_fast_cores_pick(id, cls, n, MIN_FAST, s_fast);
    if (s_nfast)
        fprintf(stderr, "[cpu] %u of %u logical processors are on the fast cores; system.fast_cores %s\n", s_nfast, n,
                s_on ? "on" : "off");
}

static int apply_locked(HANDLE h, int on)
{
    if (!s_nfast) return 0;
    return on ? s_set(h, (const ULONG*)s_fast, s_nfast) != 0 : s_set(h, NULL, 0) != 0;
}

static void add_thread(const char* name, HANDLE* to, unsigned* n, unsigned max, const int* on_at)
{
    HANDLE h = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) return;
    AcquireSRWLockExclusive(&s_lock);
    init_locked();
    const int on = *on_at;
    if (s_nfast && *n < max) {
        to[(*n)++] = h;
        const int ok = apply_locked(h, on);
        if (on) fprintf(stderr, "[cpu] %s: %s\n", name, ok ? "on the fast cores" : "Windows refused the fast cores");
        h = NULL;
    }
    ReleaseSRWLockExclusive(&s_lock);
    if (h) CloseHandle(h);
}

void ps3_fast_core_thread(const char* name) { add_thread(name, s_thread, &s_nthreads, MAX_THREADS, &s_on); }
void ps3_fast_core_spu_thread(const char* name) { add_thread(name, s_spu, &s_nspu, MAX_SPU, &s_spu_on); }

void ps3_spu_fast_cores_set(int on)
{
    AcquireSRWLockExclusive(&s_lock);
    init_locked();
    if (s_spu_on != !!on) {
        s_spu_on = !!on;
        for (unsigned i = 0; i < s_nspu; i++) apply_locked(s_spu[i], s_spu_on);
        fprintf(stderr, "[cpu] system.spu_fast_cores %s, %u threads\n", s_spu_on ? "on" : "off", s_nspu);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

int ps3_spu_fast_cores_on(void)
{
    AcquireSRWLockExclusive(&s_lock);
    init_locked();
    const int on = s_spu_on;
    ReleaseSRWLockExclusive(&s_lock);
    return on;
}

void ps3_fast_cores_set(int on)
{
    AcquireSRWLockExclusive(&s_lock);
    init_locked();
    if (s_on != !!on) {
        s_on = !!on;
        for (unsigned i = 0; i < s_nthreads; i++) apply_locked(s_thread[i], s_on);
        fprintf(stderr, "[cpu] system.fast_cores %s, %u threads\n", s_on ? "on" : "off", s_nthreads);
    }
    ReleaseSRWLockExclusive(&s_lock);
}

int ps3_fast_cores_on(void)
{
    AcquireSRWLockExclusive(&s_lock);
    init_locked();
    const int on = s_on;
    ReleaseSRWLockExclusive(&s_lock);
    return on;
}
#else
void ps3_fast_core_thread(const char* name) { (void)name; }
void ps3_fast_cores_set(int on) { (void)on; }
int  ps3_fast_cores_on(void) { return 0; }
void ps3_fast_core_spu_thread(const char* name) { (void)name; }
void ps3_spu_fast_cores_set(int on) { (void)on; }
int  ps3_spu_fast_cores_on(void) { return 0; }
#endif
