/* Pointers a title passes to cellHttp, cellHttpUtil, cellSsl, sceNpUtil and sceNpTus are guest addresses: each is
 * translated before it is read or written, and what is built from several strings stops at the end of its buffer.
 *
 *   cc -std=gnu17 -I include -o test_np_http_guest_pointers libs/network/tests/test_np_http_guest_pointers.c
 */
#include "../cellHttp.c"
#include "../cellHttpUtil.c"
#include "../cellSsl.c"
#include "../sceNpUtil.c"
#include "../sceNpTus.c"
#include <assert.h>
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

int np_is_initialized(void) { return 1; }

#define G(T, ea) ((T)(uintptr_t)(ea))
static char* put(u32 ea, const char* s) { return strcpy((char*)vm_base + ea, s); }

int main(void)
{
    ppu_vm_size = 1u << 20;
    vm_base = calloc(1, ppu_vm_size);
    assert(vm_base);

    /* cellHttp: the second client's id is big-endian too; a header is copied and logged from guest memory */
    assert(cellHttpInit(NULL, 0) == CELL_OK);
    assert(cellHttpCreateClient(G(CellHttpClientId*, 0x100)) == CELL_OK && vm_read32(0x100) == 0);
    assert(cellHttpCreateClient(G(CellHttpClientId*, 0x100)) == CELL_OK && vm_read32(0x100) == 1);
    put(0x200, "http"); put(0x210, "host.example"); put(0x230, "/path"); put(0x240, "POST");
    vm_write32(0x300, 0x200); vm_write32(0x304, 0x210); vm_write32(0x310, 0x230); vm_write32(0x314, 80);
    assert(cellHttpCreateTransaction(G(CellHttpTransId*, 0x104), 1, G(const char*, 0x240),
                                     G(const CellHttpUri*, 0x300)) == CELL_OK);
    const u32 trans = vm_read32(0x104);
    put(0x400, "X-Test"); put(0x410, "value");
    assert(cellHttpAddRequestHeader(trans, G(const char*, 0x400), G(const char*, 0x410)) == CELL_OK);
    char req[8192];
    assert(http_format_request(&s_transactions[trans], 5, req, sizeof req) == (int)strlen(req));
    assert(!strcmp(req, "POST /path HTTP/1.1\r\nHost: host.example\r\nContent-Length: 5\r\nX-Test: value\r\n\r\n"));
    /* every header slot full: longer than the 4096 bytes it used to be written into, and never past the end */
    memset(vm_base + 0x1000, 'n', 127);
    memset(vm_base + 0x1100, 'v', 511);
    while (cellHttpAddRequestHeader(trans, G(const char*, 0x1000), G(const char*, 0x1100)) == CELL_OK) {}
    char* big = malloc(4096 + sizeof s_transactions[trans].custom_headers);
    assert(http_format_request(&s_transactions[trans], 0, big, 4096 + sizeof s_transactions[trans].custom_headers) > 4096);
    assert(http_format_request(&s_transactions[trans], 0, req, 4096) == -1);
    free(big);

    /* cellHttpUtil */
    CellHttpUtilUri* u = (CellHttpUtilUri*)(vm_base + 0x2000);
    strcpy(u->scheme, "https"); strcpy(u->hostname, "h.example"); strcpy(u->path, "/p");
    strcpy(u->query, "a=1"); strcpy(u->fragment, "f");
    vm_write32(0x2000 + (u32)offsetof(CellHttpUtilUri, port), 8443);
    memset(vm_base + 0x4000, 0x55, 64);
    assert(cellHttpUtilBuildUri(G(char*, 0x4000), 64, G(const CellHttpUtilUri*, 0x2000), G(u32*, 0x108)) == CELL_OK);
    assert(!strcmp((char*)vm_base + 0x4000, "https://h.example:8443/p?a=1#f"));
    assert(vm_read32(0x108) == strlen("https://h.example:8443/p?a=1#f"));
    memset(vm_base + 0x4000, 0x55, 64);
    assert(cellHttpUtilBuildUri(G(char*, 0x4000), 10, G(const CellHttpUtilUri*, 0x2000), G(u32*, 0x108)) ==
           (s32)CELL_HTTP_UTIL_ERROR_NO_BUFFER);
    for (int i = 10; i < 64; i++) assert(vm_base[0x4000 + i] == 0x55);
    put(0x500, "Kratos!");
    assert(cellHttpUtilBase64Encode(G(char*, 0x520), 32, G(const u8*, 0x500), 7, G(u32*, 0x108)) == CELL_OK);
    assert(!strcmp((char*)vm_base + 0x520, "S3JhdG9zIQ==") && vm_read32(0x108) == 12);
    assert(cellHttpUtilBase64Decode(G(u8*, 0x560), 32, G(const char*, 0x520), 12, G(u32*, 0x108)) == CELL_OK);
    assert(!memcmp(vm_base + 0x560, "Kratos!", 7) && vm_read32(0x108) == 7);

    /* cellSsl */
    assert(cellSslGetRandomNumber(G(u8*, 0x600), 32) == CELL_OK);
    int set = 0;
    for (int i = 0; i < 32; i++) set |= vm_base[0x600 + i];
    assert(set);
    vm_write32(0x640, 8);
    assert(cellSslCertGetSerialNumber(1, G(u8*, 0x650), G(u32*, 0x640)) == CELL_OK);
    assert(vm_base[0x650] == 1 && vm_base[0x653] == 1 && vm_read32(0x640) == 4);

    /* sceNpUtil, sceNpTus */
    put(0x700, "Alice"); put(0x740, "Bob");
    assert(sceNpUtilCmpNpIdInOrder(G(const void*, 0x700), G(const void*, 0x740), G(s32*, 0x780)) == CELL_OK);
    assert((s32)vm_read32(0x780) < 0);
    s_variables[1].valid = s_variables[2].valid = 1;
    vm_write32(0x790, 1);
    assert(sceNpTusDeleteMultiSlotVariable(0, G(const u32*, 0x790), 1, NULL) == CELL_OK);
    assert(!s_variables[1].valid && s_variables[2].valid);

    free(vm_base);
    puts("guest pointers in the HTTP, SSL and NP utility calls: ok");
    return 0;
}
