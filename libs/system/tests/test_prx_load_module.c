/* cc -std=gnu17 -I include libs/system/tests/test_prx_load_module.c -lpthread \
 *    -o /tmp/test_prx_load_module && /tmp/test_prx_load_module
 *
 * sys_prx_load_module and its forms were unregistered, so a load answered
 * CELL_OK -- PRX id 0, an id no object has. Now: a firmware module (one the
 * runtime answers itself) gets a fresh positive id, a title file that is not
 * there is CELL_ENOENT, one that is there gets an id (it cannot be linked
 * here, which is logged), a null path is CELL_EFAULT and an empty one
 * CELL_PRX_ERROR_UNKNOWN_MODULE; the fd forms answer an id. */
#include "../sysPrxForUser.c"
#include <assert.h>
#include <sys/stat.h>

uint8_t* vm_base;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
ps3_guest_caller_fn g_ps3_guest_caller;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }
void spu_lockline_unlock_ea(uint32_t ea, uint32_t len) { (void)ea; (void)len; }

/* /dev_hdd0/... -> <root>/dev_hdd0/... */
static char s_root[64];
void sys_fs_translate_path(const char* p, char* out, int cap) { snprintf(out, (size_t)cap, "%s%s", s_root, p); }

static s32 load(const char* path)
{
    strcpy((char*)vm_base + 0x100, path);
    return sys_prx_load_module((const char*)(uintptr_t)0x100, 0, NULL);
}

int main(void)
{
    vm_base = calloc(1, 0x10000);
    assert(vm_base);
    strcpy(s_root, "/tmp/ps3recomp-prx-XXXXXX");
    assert(mkdtemp(s_root));

    /* Firmware modules: a fresh positive id each time, nothing on disk needed. */
    s32 a = load("/dev_flash/sys/external/libfs.sprx");
    s32 b = load("/dev_flash/sys/external/libfs.sprx");
    assert(a > 0 && b > 0 && a != b);
    assert(((u32)a >> 24) == 0x23);

    /* A title module that is not there. */
    assert(load("/dev_hdd0/game/TEST00000/USRDIR/missing.sprx") == (s32)CELL_ENOENT);

    /* One that is there: an id. */
    char dir[160], file[200];
    snprintf(dir, sizeof dir, "%s/dev_hdd0", s_root);
    assert(mkdir(dir, 0755) == 0);
    snprintf(file, sizeof file, "%s/mod.sprx", dir);
    FILE* f = fopen(file, "wb"); assert(f); fputs("SCE", f); fclose(f);
    s32 c = load("/dev_hdd0/mod.sprx");
    assert(c > 0 && c != a && c != b);

    /* Argument errors. */
    assert(sys_prx_load_module(NULL, 0, NULL) == (s32)CELL_EFAULT);
    assert(load("") == (s32)0x8001112E);

    /* The memory-container form takes the path the same way. */
    strcpy((char*)vm_base + 0x100, "/dev_flash/sys/external/libsre.sprx");
    assert(sys_prx_load_module_on_memcontainer((const char*)(uintptr_t)0x100, 1, 0, NULL) > 0);
    strcpy((char*)vm_base + 0x100, "/dev_hdd0/none.sprx");
    assert(sys_prx_load_module_on_memcontainer((const char*)(uintptr_t)0x100, 1, 0, NULL) == (s32)CELL_ENOENT);

    /* The fd forms: an id. */
    assert(sys_prx_load_module_by_fd(3, 0, 0, NULL) > 0);
    assert(sys_prx_load_module_on_memcontainer_by_fd(3, 0, 1, 0, NULL) > 0);

    assert(sys_prx_register_library((void*)(uintptr_t)0x200) == CELL_OK);

    unlink(file); rmdir(dir); rmdir(s_root);
    free(vm_base);
    puts("test_prx_load_module: ok");
    return 0;
}
