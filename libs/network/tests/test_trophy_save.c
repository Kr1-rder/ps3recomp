/* The unlock file is replaced in one step: a save that fails keeps the one from before.
 * clang -std=gnu17 -I include libs/network/tests/test_trophy_save.c libs/network/trophy_set.c
 *   -Wl,-dead_strip -o /tmp/test_trophy_save && /tmp/test_trophy_save
 * (on Linux: -ffunction-sections -fdata-sections -Wl,--gc-sections) */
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

int main(void)
{
    char root[] = "/tmp/ps3recomp-trophy-XXXXXX";
    assert(mkdtemp(root));
    vm_base = calloc(1, 65536);
    assert(vm_base);
    snprintf((char*)vm_base + 0x400, 256, "%s/trophies", root);
    sceNpTrophySetStoragePath((const char*)0x400);

    TrophyContext c;
    memset(&c, 0, sizeof c);
    memcpy(c.commId.data, "NPWR00000", 9);
    c.total_trophies = SCE_NP_TROPHY_MAX_NUM_TROPHIES;
    c.unlocked[3] = 1;
    c.unlock_time[3] = 1700000000;
    trophy_save(&c);
    c.unlocked[7] = 1;
    c.unlock_time[7] = 1700000001;
    trophy_save(&c);

    TrophyContext l = c;
    memset(l.unlocked, 0, sizeof l.unlocked);
    trophy_load(&l);
    assert(trophy_count_unlocked(&l) == 2 && l.unlocked[3] && l.unlock_time[7] == 1700000001);

    /* no temporary file left, and one that cannot be written leaves the saved file as it was */
    char path[1024], tmp[1040];
    trophy_get_filepath(&c.commId, path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    assert(!trophy_file_exists(tmp));
#ifdef __linux__
    assert(symlink("/dev/full", tmp) == 0);
    c.unlocked[9] = 1;
    trophy_save(&c);
    memset(l.unlocked, 0, sizeof l.unlocked);
    trophy_load(&l);
    assert(trophy_count_unlocked(&l) == 2 && l.unlocked[3] && l.unlocked[7]);
#endif
    char cmd[1100];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    assert(system(cmd) == 0);
    free(vm_base);
    puts("Trophy unlocks are saved in one step");
    return 0;
}
