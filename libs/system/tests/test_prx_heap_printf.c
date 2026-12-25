/* cc -std=gnu17 -I include -ffunction-sections -fdata-sections -Wl,--gc-sections \
 *    libs/system/tests/test_prx_heap_printf.c -pthread -o /tmp/test_prx_heap_printf && /tmp/test_prx_heap_printf
 *
 * sysPrxForUser's own heap and printf: one allocation too large fails alone, realloc keeps every byte, and a string
 * longer than the formatter's buffer comes out whole. Reserves the guest space (sparse), touches little of it. */
#include "../sysPrxForUser.c"
#include <sys/mman.h>

u8* vm_base;
int g_resv_store_active = 0;
uint32_t g_ww_lo = 0, g_ww_hi = 0;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
int  spu_coh_is_reserved(uint32_t addr) { (void)addr; return 0; }
void spu_lockline_lock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_coh_notify_write(uint32_t addr) { (void)addr; }
void ps3_ww_report_inline(uint32_t addr, uint64_t val, int width) { (void)addr; (void)val; (void)width; }
unsigned int ppu_active_lr(void) { return 0; }

static unsigned failures;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); failures++; } } while (0)
#define G(ea) ((void*)(uintptr_t)(ea))

int main(void)
{
    vm_base = mmap(NULL, 1ull << 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (vm_base == MAP_FAILED) { perror("mmap"); return 1; }

    const u32 a = yz_heap_alloc(100, 16);
    CHECK(a);
    CHECK(yz_heap_alloc(YZ_HEAP_END - YZ_HEAP_BASE - 64, 16) == 0);      /* no room */
    CHECK(yz_heap_alloc(0xFFFFFFF0u, 16) == 0);                          /* size + header would wrap */
    CHECK(yz_heap_alloc(16, 0xFFFFFFF0u) == 0);
    const u32 b = yz_heap_alloc(100, 16);                                /* the ones after still work */
    CHECK(b && b != a);

    for (u32 i = 0; i < 103; i++) vm_base[a + i] = (u8)(i + 1);
    const u32 r = (u32)(uintptr_t)_sys_realloc(G(a), 103);
    int same = r != 0;
    for (u32 i = 0; i < 103 && r; i++) same &= vm_base[r + i] == (u8)(i + 1);
    CHECK(same);

    const u32 FMT = 0x10000, STR = 0x11000, OUT = 0x20000;
    memset(vm_base + STR, 'x', 3000);
    strcpy((char*)vm_base + FMT, "<%s>");
    CHECK(_sys_snprintf(G(OUT), 0x1000, G(FMT), (unsigned long long)STR) == 3002);
    CHECK(vm_base[OUT + 3001] == '>' && vm_base[OUT + 3000] == 'x' && vm_base[OUT + 3002] == 0);
    strcpy((char*)vm_base + FMT, "%2000d|");                             /* wider than the buffer: cut, not read past */
    CHECK(_sys_snprintf(G(OUT), 0x1000, G(FMT), 7ull) == 1024);
    strcpy((char*)vm_base + FMT, "%*d,%.*s,%-4d.");
    strcpy((char*)vm_base + STR, "abcdef");
    _sys_snprintf(G(OUT), 0x1000, G(FMT), 5ull, 42ull, 3ull, (unsigned long long)STR, 9ull);
    CHECK(strcmp((char*)vm_base + OUT, "   42,abc,9   .") == 0);
    _sys_snprintf(G(OUT), 0x1000, G(FMT), 1ull, 42ull, (unsigned long long)-1, (unsigned long long)STR, 9ull);
    CHECK(strcmp((char*)vm_base + OUT, "42,abcdef,9   .") == 0);

    printf("[%s] sysPrxForUser heap and printf (%u failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
