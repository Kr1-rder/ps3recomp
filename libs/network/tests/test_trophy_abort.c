/* cc -std=gnu17 -I include libs/network/tests/test_trophy_abort.c \
 *    libs/network/trophy_set.c -o /tmp/test_trophy_abort && /tmp/test_trophy_abort
 *
 * sceNpTrophyAbortHandle was unregistered (God of War: Ascension imports it),
 * so it answered CELL_OK whatever the handle. Now: NOT_INITIALIZED before
 * Init, INVALID_HANDLE for a handle not created (or destroyed), CELL_OK for a
 * live one, after which RegisterContext with it answers ABORT; a destroyed and
 * re-created handle is fresh again. */
#include "../sceNpTrophy.c"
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
ps3_guest_caller_fn g_ps3_guest_caller;
s32 cellSysutil_language(void) { return 1; }
void sys_fs_translate_path(const char* guest, char* out, int cap) { snprintf(out, (size_t)cap, "%s", guest); }
s32 cellSysutilQueueGuestCallbackArgs(u32 opd, const u64 args[8]) { (void)opd; (void)args; return CELL_OK; }

int main(void)
{
    vm_base = calloc(1, 65536);
    assert(vm_base);
    assert(sceNpTrophyAbortHandle(1) == (s32)SCE_NP_TROPHY_ERROR_NOT_INITIALIZED);
    assert(sceNpTrophyInit(NULL, 0, 0, 0) == CELL_OK);
    assert(sceNpTrophyAbortHandle(0) == (s32)SCE_NP_TROPHY_ERROR_INVALID_HANDLE);
    assert(sceNpTrophyAbortHandle(1) == (s32)SCE_NP_TROPHY_ERROR_INVALID_HANDLE);
    assert(sceNpTrophyAbortHandle(SCE_NP_TROPHY_MAX_HANDLES + 1) == (s32)SCE_NP_TROPHY_ERROR_INVALID_HANDLE);

    memcpy(vm_base + 0x100, "NPWR00000", 10);
    assert(sceNpTrophyCreateContext((void*)0x200, (void*)0x100, NULL, 0) == CELL_OK);
    assert(sceNpTrophyCreateHandle((void*)0x204) == CELL_OK);
    const SceNpTrophyHandle h = (SceNpTrophyHandle)vm_read32(0x204);
    assert(sceNpTrophyAbortHandle(h) == CELL_OK);
    assert(sceNpTrophyAbortHandle(h) == CELL_OK);          /* again: still a live handle */
    assert(sceNpTrophyRegisterContext(1, h, 0x300, 0, 0) == (s32)SCE_NP_TROPHY_ERROR_ABORT);
    assert(!s_contexts[1].registered);

    assert(sceNpTrophyDestroyHandle(h) == CELL_OK);
    assert(sceNpTrophyAbortHandle(h) == (s32)SCE_NP_TROPHY_ERROR_INVALID_HANDLE);
    assert(sceNpTrophyCreateHandle((void*)0x204) == CELL_OK);
    assert((SceNpTrophyHandle)vm_read32(0x204) == h);      /* the slot again, not aborted */
    assert(!s_handles[h].aborted);

    assert(sceNpTrophyTerm() == CELL_OK);
    free(vm_base);
    puts("test_trophy_abort: ok");
    return 0;
}
