/* spurs_lfqueue.c -- cellSpursLFQueueDetachLv2EventQueue's body.
 *
 * A CellSpursLFQueue (CellSyncLFQueue, one 128-byte line, big-endian) that has
 * its lv2 event queues attached holds, as cellSpursLFQueueAttachLv2EventQueue
 * leaves it:
 *
 *   ANY2ANY (direction 3 at +0x24): two event queues, ids at +0x78 and +0x7C;
 *     the SPU ports they are attached to the SPURS instance on, bytes +0x20 and
 *     +0x21; a PPU event port connected to each queue, the first at +0x28 and
 *     the second split into two halves, +0x30 (high) and +0x50 (low).
 *   any other direction: one event queue, its id in the low word of the u64 at
 *     +0x78, and its SPU port in the u32 at +0x20.
 *
 * Detached, the ports read 0xFF (bytes +0x20 and +0x21), or 0xFFFFFFFF (u32 at
 * +0x20); an attach refuses any other state with CELL_SPURS_TASK_ERROR_STAT.
 * The queue's eaSignal (+0x70) names its owner: a CellSpurs (an address with a
 * low bit set, the low four bits being flags) or a taskset, whose CellSpurs is
 * the low word of its +0x60.
 *
 * Detach undoes the attach: the PPU ports disconnected and destroyed, the SPU
 * ports detached from the SPURS instance, the event queues destroyed (waking
 * anything blocked in them), and the line back to the detached state, so the
 * queue can be attached again. Before this the import was unregistered and
 * answered CELL_OK with nothing done: a second attach after a detach then
 * found the old ports and failed with STAT.
 *
 * A queue whose line records no event queue ids (the runtime's own attach,
 * which writes nothing) is left untouched and answered CELL_OK: there is
 * nothing to undo, and bytes +0x20..+0x2F belong to the SPU consumer then.
 *
 * Errors, as the task library's: NULL_POINTER (0x80410911) for no queue, ALIGN
 * (0x80410910) for one not 128-byte aligned, STAT (0x8041090F) for one with no
 * queues attached.
 */
#include "spurs_taskset.h"   /* vm_read* / vm_write* (BE guest accessors) */
#include "../../runtime/ppu/ppu_context.h"
#include <stdint.h>
#include <string.h>

extern int32_t cellSpursDetachLv2EventQueue(void* spurs, uint8_t port);
extern int64_t sys_event_port_disconnect(ppu_context* ctx);
extern int64_t sys_event_port_destroy(ppu_context* ctx);
extern int64_t sys_event_queue_destroy(ppu_context* ctx);

static void lfq_syscall1(int64_t (*fn)(ppu_context*), uint32_t a0, uint32_t a1)
{
    ppu_context c;
    memset(&c, 0, sizeof c);
    c.gpr[3] = a0;
    c.gpr[4] = a1;
    fn(&c);
}

static void lfq_drop_ppu_port(uint32_t port)
{
    if (!port) return;
    lfq_syscall1(sys_event_port_disconnect, port, 0);
    lfq_syscall1(sys_event_port_destroy, port, 0);
}

/* The owner's CellSpurs. Read only once there is something to undo: the
 * runtime's own attach records nothing, and its line is then not looked
 * through, so a stray eaSignal cannot send the read off the VM. */
static uint32_t lfq_owner_spurs(uint32_t owner)
{
    return (owner & 0xFu) ? (owner & ~0xFu) : (owner ? vm_read32(owner + 0x64) : 0);
}

int32_t spurs_lfqueue_detach(uint32_t q)
{
    if (!q)       return (int32_t)0x80410911u;
    if (q & 0x7F) return (int32_t)0x80410910u;
    const int any2any = vm_read32(q + 0x24) == 3u;

    if (any2any) {
        const uint8_t sp0 = vm_read8(q + 0x20), sp1 = vm_read8(q + 0x21);
        const uint32_t eq0 = vm_read32(q + 0x78), eq1 = vm_read32(q + 0x7C);
        if (sp0 == 0xFF && sp1 == 0xFF) return (int32_t)0x8041090Fu;
        if (!eq0 && !eq1) return 0;   /* an attach that recorded nothing: nothing to undo */
        const uint32_t spurs = lfq_owner_spurs(vm_read32(q + 0x74));
        const uint32_t ppu0 = vm_read32(q + 0x28);
        const uint32_t ppu1 = ((uint32_t)vm_read16(q + 0x30) << 16) | vm_read16(q + 0x50);
        lfq_drop_ppu_port(ppu0);
        lfq_drop_ppu_port(ppu1);
        if (spurs && sp0 != 0xFF) cellSpursDetachLv2EventQueue((void*)(uintptr_t)spurs, sp0);
        if (spurs && sp1 != 0xFF) cellSpursDetachLv2EventQueue((void*)(uintptr_t)spurs, sp1);
        if (eq0) lfq_syscall1(sys_event_queue_destroy, eq0, 0);
        if (eq1) lfq_syscall1(sys_event_queue_destroy, eq1, 0);
        vm_write8(q + 0x20, 0xFF);
        vm_write8(q + 0x21, 0xFF);
        vm_write32(q + 0x28, 0);
        vm_write16(q + 0x30, 0);
        vm_write16(q + 0x50, 0);
        vm_write32(q + 0x78, 0);
        vm_write32(q + 0x7C, 0);
    } else {
        const uint32_t sp = vm_read32(q + 0x20);
        const uint32_t eq = (uint32_t)vm_read64(q + 0x78);
        if (sp == 0xFFFFFFFFu) return (int32_t)0x8041090Fu;
        if (!eq) return 0;
        const uint32_t spurs = lfq_owner_spurs(vm_read32(q + 0x74));
        if (spurs) cellSpursDetachLv2EventQueue((void*)(uintptr_t)spurs, (uint8_t)sp);
        lfq_syscall1(sys_event_queue_destroy, eq, 0);
        vm_write32(q + 0x20, 0xFFFFFFFFu);
        vm_write64(q + 0x78, 0);
    }
    return 0;
}
