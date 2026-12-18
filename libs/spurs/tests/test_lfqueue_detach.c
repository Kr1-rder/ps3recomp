/* cc -std=gnu17 -I include libs/spurs/tests/test_lfqueue_detach.c \
 *    -o /tmp/test_lfqueue_detach && /tmp/test_lfqueue_detach
 *
 * cellSpursLFQueueDetachLv2EventQueue (libs/spurs/spurs_lfqueue.c) undoes what
 * an attach left in the queue's line: PPU ports disconnected and destroyed,
 * SPU ports detached from the SPURS instance, event queues destroyed, and the
 * line back to its detached state so the queue can be attached again. It was
 * unregistered, so it answered CELL_OK with nothing done and a re-attach found
 * the old ports (CELL_SPURS_TASK_ERROR_STAT). */
#include "../spurs_lfqueue.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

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

/* What the detach asked of the kernel and of SPURS, in order. */
static char log_buf[512];
static void note(const char* what, uint32_t a, uint32_t b)
{
    char one[64];
    snprintf(one, sizeof one, "%s(%X,%X) ", what, a, b);
    strncat(log_buf, one, sizeof log_buf - strlen(log_buf) - 1);
}
int32_t cellSpursDetachLv2EventQueue(void* spurs, uint8_t port)
{
    note("spursdetach", (uint32_t)(uintptr_t)spurs, port);
    return 0;
}
int64_t sys_event_port_disconnect(ppu_context* c) { note("disconnect", (uint32_t)c->gpr[3], 0); return 0; }
int64_t sys_event_port_destroy(ppu_context* c)    { note("portdestroy", (uint32_t)c->gpr[3], 0); return 0; }
int64_t sys_event_queue_destroy(ppu_context* c)   { note("qdestroy", (uint32_t)c->gpr[3], (uint32_t)c->gpr[4]); return 0; }

#define Q      0x10000u
#define TS     0x20000u   /* a taskset; its CellSpurs* is the low word of +0x60 */
#define SPURS  0x30000u

int main(void)
{
    vm_base = calloc(1, 0x40000);

    /* Argument errors. */
    assert(spurs_lfqueue_detach(0) == (int32_t)0x80410911u);
    assert(spurs_lfqueue_detach(Q + 0x40) == (int32_t)0x80410910u);

    /* ANY2ANY, owned by a taskset, attached as cellSpursLFQueueAttachLv2EventQueue leaves it. */
    vm_write32(TS + 0x64, SPURS);
    vm_write32(Q + 0x24, 3);
    vm_write64(Q + 0x70, TS);
    vm_write32(Q + 0x78, 11);          /* event queues */
    vm_write32(Q + 0x7C, 12);
    vm_write8(Q + 0x20, 0x05);         /* SPU ports */
    vm_write8(Q + 0x21, 0x06);
    vm_write32(Q + 0x28, 0x21);        /* PPU port 0 */
    vm_write16(Q + 0x30, 0x0001);      /* PPU port 1 = 0x00010022, split */
    vm_write16(Q + 0x50, 0x0022);
    vm_write32(Q + 0x10, 0x80);        /* size: not the detach's to touch */
    assert(spurs_lfqueue_detach(Q) == 0);
    assert(strcmp(log_buf,
        "disconnect(21,0) portdestroy(21,0) disconnect(10022,0) portdestroy(10022,0) "
        "spursdetach(30000,5) spursdetach(30000,6) qdestroy(B,0) qdestroy(C,0) ") == 0);
    assert(vm_read8(Q + 0x20) == 0xFF && vm_read8(Q + 0x21) == 0xFF);
    assert(vm_read32(Q + 0x28) == 0 && vm_read16(Q + 0x30) == 0 && vm_read16(Q + 0x50) == 0);
    assert(vm_read32(Q + 0x78) == 0 && vm_read32(Q + 0x7C) == 0);
    assert(vm_read32(Q + 0x10) == 0x80);
    /* Detached: a second detach is STAT, and asks nothing. */
    log_buf[0] = 0;
    assert(spurs_lfqueue_detach(Q) == (int32_t)0x8041090Fu);
    assert(log_buf[0] == 0);

    /* One direction, owned by the SPURS instance itself (flag bits in the low nibble). */
    memset(vm_base + Q, 0, 128);
    vm_write32(Q + 0x24, 1);
    vm_write64(Q + 0x70, SPURS | 1);
    vm_write64(Q + 0x78, 9);
    vm_write32(Q + 0x20, 2);
    assert(spurs_lfqueue_detach(Q) == 0);
    assert(strcmp(log_buf, "spursdetach(30000,2) qdestroy(9,0) ") == 0);
    assert(vm_read32(Q + 0x20) == 0xFFFFFFFFu && vm_read64(Q + 0x78) == 0);
    log_buf[0] = 0;
    assert(spurs_lfqueue_detach(Q) == (int32_t)0x8041090Fu);

    /* An attach that recorded no queue (the runtime's own, which writes
     * nothing): CELL_OK and the line left as it was. */
    memset(vm_base + Q, 0, 128);
    vm_write32(Q + 0x24, 3);
    vm_write8(Q + 0x22, 0x7E);
    assert(spurs_lfqueue_detach(Q) == 0);
    assert(log_buf[0] == 0);
    for (uint32_t o = 0; o < 128; o++)
        assert(vm_base[Q + o] == (o == 0x22 ? 0x7E : o == 0x27 ? 3 : 0));

    /* The same with an eaSignal that points off the VM (a taskset-style
     * owner, low nibble clear): nothing to undo, so it is not followed. */
    memset(vm_base + Q, 0, 128);
    vm_write32(Q + 0x24, 3);
    vm_write64(Q + 0x70, 0xFFFFF000u);
    assert(spurs_lfqueue_detach(Q) == 0);
    memset(vm_base + Q, 0, 128);
    vm_write32(Q + 0x24, 1);
    vm_write32(Q + 0x20, 2);
    vm_write64(Q + 0x70, 0xFFFFF000u);
    assert(spurs_lfqueue_detach(Q) == 0);
    assert(log_buf[0] == 0);

    puts("test_lfqueue_detach: ok");
    return 0;
}
