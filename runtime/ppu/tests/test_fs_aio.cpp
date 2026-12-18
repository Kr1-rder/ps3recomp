/*
 * ps3recomp - cellFsAioRead on a shared fd (ppu_fs.cpp).
 *
 * An AIO read names its own offset. It must not move the fd's position for
 * the plain cellFsRead that follows, and several guest threads (FIOS media
 * threads, audio streamers) issue them on one fd at once. The fixture writes
 * a file whose every 4-byte word holds its own offset, then checks both:
 * a cellFsRead after an AIO read continues from the fd's position, and
 * reads racing from four threads each get the words they asked for. Then
 * cellFsAioWrite: the bytes land at the aio's offset, the fd's position
 * stays, the callback gets the size and an id, and a read-only or unknown fd
 * reports CELL_FS_EBADF through the callback.
 *
 *   tools/test_ppu_fs_aio.py
 *   test_fs_aio [DIR]     (DIR: where the file goes; default the temp dir)
 */
#include "ppu_fs.cpp"
#include <thread>
#include <vector>

/* ---- link stubs: nothing on the paths this test drives calls them ---- */
extern "C" {
uint8_t* vm_base = nullptr;
uint32_t ppu_vm_size = 0;
void vm_write32(uint64_t a, uint32_t v) { uint32_t be = __builtin_bswap32(v); memcpy(vm_base + a, &be, 4); }
void vm_write64(uint64_t a, uint64_t v) { uint64_t be = __builtin_bswap64(v); memcpy(vm_base + a, &be, 8); }
void ppu_guest_caller(char* out, size_t n) { if (n) out[0] = 0; }
void ps3_vfs_ps3game_fallback(char* path, size_t cap) { (void)path; (void)cap; }
void ydkj_host_bt(const char* tag) { (void)tag; }
void ps3_hle_register_ctx(uint32_t, const char*, void (*)(ppu_context*)) {}
}
ps3_guest_caller_fn g_ps3_guest_caller = nullptr;
const char* edat_resolve(const char* host_path, char* buf, size_t cap) { (void)buf; (void)cap; return host_path; }
extern "C" { void (*g_ps3_mark_hook)(const char*, const char*) = nullptr; }

/* The last AIO completion: (aio, error, id, size). */
static uint64_t g_cb[4]; static int g_cb_calls;
static void capture(uint32_t opd, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                    uint64_t, uint64_t, uint64_t, uint64_t)
{
    (void)opd; g_cb[0] = a0; g_cb[1] = a1; g_cb[2] = a2; g_cb[3] = a3; g_cb_calls++;
}

static uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }
static uint64_t rd64(uint32_t a) { uint64_t v; memcpy(&v, vm_base + a, 8); return __builtin_bswap64(v); }
static void wr32(uint32_t a, uint32_t v) { vm_write32(a, v); }
static void wr64(uint32_t a, uint64_t v) { vm_write64(a, v); }

static int fails = 0;
#define CHECK(c, ...) do { printf((c) ? "[PASS] " : "[FAIL] "); printf(__VA_ARGS__); printf("\n"); \
                           if (!(c)) fails++; } while (0)

static const uint32_t WORDS = 1u << 16;   /* 256 KiB file */

/* One AIO read of `len` bytes at `off` into guest `buf`, through a CellFsAio
 * at guest `aio`: {fd u32, pad, offset u64, buf u32, pad, size u64}. */
static void aio_read(uint32_t aio, uint32_t fd, uint64_t off, uint32_t buf, uint64_t len)
{
    wr32(aio + 0x00, fd); wr64(aio + 0x08, off); wr32(aio + 0x10, buf); wr64(aio + 0x18, len);
    ppu_context ctx; memset(&ctx, 0, sizeof ctx);
    ctx.gpr[3] = aio; ctx.gpr[4] = 0; ctx.gpr[5] = 0;
    cellFsAioRead(&ctx);
}

/* Every word at file offset o holds o (big-endian), so a buffer read from
 * offset `off` is right iff word i holds off + 4*i. */
static bool holds(uint32_t buf, uint64_t off, uint32_t len)
{
    for (uint32_t i = 0; i < len; i += 4) if (rd32(buf + i) != (uint32_t)(off + i)) return false;
    return true;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    static uint8_t mem[1 << 20];
    vm_base = mem; ppu_vm_size = sizeof mem;

    const char* dir = argc > 1 ? argv[1] : getenv("TMPDIR");
    if (!dir) dir = "/tmp";
    char host[1100];
    snprintf(host, sizeof host, "%s/ps3recomp_fs_aio.bin", dir);
    {
        FILE* f = fopen(host, "wb");
        if (!f) { printf("FAIL: could not create %s\n", host); return 1; }
        for (uint32_t i = 0; i < WORDS; i++) { uint32_t be = __builtin_bswap32(i * 4); fwrite(&be, 4, 1, f); }
        fclose(f);
    }

    ppu_vfs_root = dir;
    strcpy((char*)mem + 0x100, "/dev_hdd1/ps3recomp_fs_aio.bin");
    ppu_context ctx;
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = 0x100; ctx.gpr[4] = 0 /* O_RDONLY */; ctx.gpr[5] = 0x200;
    cellFsOpen(&ctx);
    const uint32_t fd = rd32(0x200);
    CHECK((uint32_t)ctx.gpr[3] == 0, "cellFsOpen returns CELL_OK (fd %u)", fd);
    if ((uint32_t)ctx.gpr[3] != 0) { remove(host); return 1; }

    /* 1. The fd's position survives an AIO read. */
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = fd; ctx.gpr[4] = 0x40; ctx.gpr[5] = 0 /* SET */; ctx.gpr[6] = 0x208;
    cellFsLseek(&ctx);
    aio_read(0x300, fd, 0x8000, 0x1000, 0x100);
    CHECK(holds(0x1000, 0x8000, 0x100), "the AIO read returns the words at its own offset");
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = fd; ctx.gpr[4] = 0x2000; ctx.gpr[5] = 16; ctx.gpr[6] = 0x210;
    cellFsRead(&ctx);
    CHECK(rd64(0x210) == 16 && holds(0x2000, 0x40, 16),
          "cellFsRead after it continues from the fd's position 0x40 (got word 0x%08X)", rd32(0x2000));

    /* 2. AIO reads racing on the same fd each get their own bytes. */
    const int THREADS = 4, ROUNDS = 2000;
    const uint32_t LEN = 0x400;
    std::vector<int> bad(THREADS, 0);
    std::vector<std::thread> ts;
    for (int t = 0; t < THREADS; t++)
        ts.emplace_back([&, t] {
            const uint32_t aio = 0x400 + 0x40 * t, buf = 0x10000 + 0x10000 * t;
            uint32_t seed = 0x9E3779B9u * (t + 1);
            for (int r = 0; r < ROUNDS; r++) {
                seed = seed * 1664525u + 1013904223u;
                const uint64_t off = (uint64_t)(seed % (WORDS * 4 - LEN)) & ~3ull;
                aio_read(aio, fd, off, buf, LEN);
                if (!holds(buf, off, LEN)) bad[t]++;
            }
        });
    for (auto& th : ts) th.join();
    int total = 0; for (int b : bad) total += b;
    CHECK(total == 0, "%d racing AIO reads over %d threads, %d returned the wrong bytes",
          THREADS * ROUNDS, THREADS, total);

    /* 3. cellFsAioWrite. */
    g_ps3_guest_caller = capture;
    const uint32_t AIO = 0x600, CB = 0x700, IDP = 0x720, SRC = 0x3000;
    for (uint32_t i = 0; i < 64; i += 4) wr32(SRC + i, 0xC0DE0000u + i);
    auto aio_write = [&](uint32_t wfd, uint64_t off, uint32_t len) {
        wr32(AIO + 0x00, wfd); wr64(AIO + 0x08, off); wr32(AIO + 0x10, SRC); wr64(AIO + 0x18, len);
        wr32(IDP, 0);
        ppu_context c; memset(&c, 0, sizeof c);
        c.gpr[3] = AIO; c.gpr[4] = IDP; c.gpr[5] = CB;
        cellFsAioWrite(&c);
        return (uint32_t)c.gpr[3];
    };
    strcpy((char*)mem + 0x140, "/dev_hdd1/ps3recomp_fs_aio.bin");
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = 0x140; ctx.gpr[4] = 2 /* O_RDWR */; ctx.gpr[5] = 0x204;
    cellFsOpen(&ctx);
    const uint32_t wfd = rd32(0x204);
    CHECK((uint32_t)ctx.gpr[3] == 0, "cellFsOpen O_RDWR returns CELL_OK (fd %u)", wfd);
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = wfd; ctx.gpr[4] = 0x80; ctx.gpr[5] = 0; ctx.gpr[6] = 0x208;
    cellFsLseek(&ctx);
    g_cb_calls = 0;
    uint32_t rc = aio_write(wfd, 0x1000, 64);   /* CHECK evaluates its condition twice */
    CHECK(rc == 0, "cellFsAioWrite submits with CELL_OK");
    CHECK(g_cb_calls == 1 && g_cb[0] == AIO && (int32_t)g_cb[1] == 0 && g_cb[3] == 64,
          "the callback gets (aio, CELL_OK, id, 64): calls %d err 0x%08X size %llu",
          g_cb_calls, (uint32_t)g_cb[1], (unsigned long long)g_cb[3]);
    CHECK(rd32(IDP) != 0 && rd32(IDP) == (uint32_t)g_cb[2], "the id written is the callback's (%u)", rd32(IDP));
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = wfd; ctx.gpr[4] = 0x5000; ctx.gpr[5] = 8; ctx.gpr[6] = 0x210;
    cellFsRead(&ctx);
    CHECK(holds(0x5000, 0x80, 8), "the fd's position (0x80) survives the AIO write");
    {
        FILE* f = fopen(host, "rb");
        uint8_t got[72] = {0};
        if (f) { fseek(f, 0x1000 - 4, SEEK_SET); fread(got, 1, sizeof got, f); fclose(f); }
        bool ok = got[0] == 0 && got[1] == 0 && got[2] == 0x0F && got[3] == 0xFC;   /* word 0xFFC untouched */
        for (uint32_t i = 0; i < 64; i++) ok = ok && got[4 + i] == mem[SRC + i];
        ok = ok && got[68] == 0 && got[69] == 0 && got[70] == 0x10 && got[71] == 0x40;   /* word 0x1040 untouched */
        CHECK(ok, "the 64 bytes are in the file at 0x1000 and nothing around them moved");
    }
    g_cb_calls = 0;
    rc = aio_write(fd, 0x1000, 16);
    CHECK(rc == 0 && g_cb_calls == 1 && (uint32_t)g_cb[1] == 0x8001002Au && g_cb[3] == 0,
          "a read-only fd: the callback gets CELL_FS_EBADF and 0 bytes (err 0x%08X)", (uint32_t)g_cb[1]);
    g_cb_calls = 0;
    rc = aio_write(77, 0, 16);
    CHECK(rc == 0 && g_cb_calls == 1 && (uint32_t)g_cb[1] == 0x8001002Au,
          "an fd that is not open: CELL_FS_EBADF (err 0x%08X)", (uint32_t)g_cb[1]);
    /* A buffer past the end of guest memory: nothing written, no read off
     * the VM (ppu_vm_size - buf used to wrap to ~2^64 bytes). */
    g_cb_calls = 0;
    wr32(AIO + 0x00, wfd); wr64(AIO + 0x08, 0x1000); wr32(AIO + 0x10, ppu_vm_size + 0x1000u); wr64(AIO + 0x18, 16);
    {
        ppu_context c; memset(&c, 0, sizeof c);
        c.gpr[3] = AIO; c.gpr[4] = IDP; c.gpr[5] = CB;
        cellFsAioWrite(&c);
        rc = (uint32_t)c.gpr[3];
    }
    CHECK(rc == 0 && g_cb_calls == 1 && g_cb[3] == 0,
          "a buffer past guest memory writes nothing (size %llu)", (unsigned long long)g_cb[3]);
    g_ps3_guest_caller = nullptr;
    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = wfd;
    cellFsClose(&ctx);

    memset(&ctx, 0, sizeof ctx); ctx.gpr[3] = fd;
    cellFsClose(&ctx);
    remove(host);
    printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails ? 1 : 0;
}
