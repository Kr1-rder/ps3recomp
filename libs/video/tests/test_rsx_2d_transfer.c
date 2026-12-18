/* The RSX 2D transfer engines in cellGcmSys.c that move memory without the
 * 3D pipeline: NV0039 (memory to memory, cellGcmSetTransferData) and NV309E
 * (the swizzled surface an NV3089 scaled-image blit can write).
 *
 * NV0039: LINE_COUNT lines of LINE_LENGTH_IN bytes from OFFSET_IN + n *
 * PITCH_IN to OFFSET_OUT + n * PITCH_OUT, BUFFER_NOTIFY the trigger. Checked
 * against hand-worked results (pitch copies, a block that overlaps itself, a
 * line longer than the destination pitch, a negative pitch, a zero pitch,
 * FORMAT's byte increments, zero lines/lengths, a copy past local memory) and,
 * over a sweep of shapes, against a byte-by-byte model of the same rules --
 * with main-memory sides whose consecutive IO pages are not consecutive in
 * the effective address space. Then through the FIFO walker: the eight-word
 * run cellGcmSetTransferData emits on subchannel 1 is a copy, not NV4097
 * state, unless SET_OBJECT bound subchannel 1 to the 3D object.
 *
 * NV309E: an NV3089 blit whose SET_CONTEXT_SURFACE is libgcm's swizzled
 * surface handle writes each output pixel at its Morton offset in the surface
 * NV309E's SET_FORMAT / SET_OFFSET / SET_CONTEXT_DMA_IMAGE describe, clipped to
 * the surface and to the clip rectangle; the offsets agree with
 * rsx_swizzle_offset (rsx_texture_layout.c), the texture decoder's.
 *
 * gcc -std=gnu17 -Wall -Wextra -Wno-unused-parameter -I include -I libs/video
 *   -ffunction-sections -fdata-sections libs/video/tests/test_rsx_2d_transfer.c
 *   libs/video/rsx_texture_layout.c -Wl,--gc-sections -pthread -lm
 *   -o /tmp/test_rsx_2d_transfer && /tmp/test_rsx_2d_transfer
 *   (clang on macOS: -Wl,-dead_strip in place of the sections flags)
 */
#include "../cellGcmSys.c"
#include "../rsx_texture_layout.h"
#include <stdio.h>
#include <stdlib.h>
int spu_taskset_round_busy(uint32_t* ts, uint32_t* tid) { (void)ts; (void)tid; return 0; }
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
PPU_THREAD_LOCAL ppu_context* g_active_ctx;
u32 g_rsx_last_reference;
void (*g_spu_put_hook)(uint32_t ea, uint32_t size);
void (*g_spu_get_observer)(uint32_t ea, uint32_t size);
void ppu_dump_bctrl_ring(uint32_t n, const char* why) { (void)n; (void)why; }
void ppu_dump_guest_stack(ppu_context* c, const char* why) { (void)c; (void)why; }
void spurs_debug_dump(const char* why) { (void)why; }
void rsx_raise_user_cmd(uint32_t arg) { (void)arg; }
void rsx_state_init(rsx_state* state) { (void)state; }
int  rsx_process_vp_run(rsx_state* state, u32 method, const u8* src, u32 count)
{ (void)state; (void)method; (void)src; (void)count; return 0; }
rsx_backend* rsx_get_backend(void) { return NULL; }
int  rsx_live_draw_enabled(void) { return 0; }
void rsx_live_draw_method(u32 method, u32 arg) { (void)method; (void)arg; }
int  rsx_live_draw_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 w, u32 h)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)w; (void)h; return 0; }
void rsx_live_draw_note_resolve(u32 a, u32 b, u32 c, u32 d) { (void)a; (void)b; (void)c; (void)d; }
int  rsx_live_draw_resolve_blit(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h,
                                u32 i, u32 j, u32 k, u32 l)
{ (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h; (void)i; (void)j; (void)k; (void)l; return 0; }
void rsx_draw_engine_method(u32 method, u32 arg) { (void)method; (void)arg; }
void rsx_draw_engine_note_flip(u32 buffer_id) { (void)buffer_id; }

/* The 3D methods the walker delivers (to tell an NV0039 run from NV4097 state). */
static u32 s_3d_m[64], s_3d_n;
int rsx_process_method(rsx_state* state, u32 method, u32 data)
{
    (void)state; (void)data;
    if (s_3d_n < 64) s_3d_m[s_3d_n] = method;
    s_3d_n++;
    return 0;
}

/* The draw engine's write-back / write-in calls, recorded. */
static int s_engine_on;
static u32 s_er_n, s_er[5], s_ew_n, s_ew[5];
int  rsx_draw_engine_enabled(void) { return s_engine_on; }
void rsx_draw_engine_guest_read(u32 l, u32 o, u32 p, u32 w, u32 h)
{ s_er_n++; s_er[0] = l; s_er[1] = o; s_er[2] = p; s_er[3] = w; s_er[4] = h; }
void rsx_draw_engine_guest_wrote(u32 l, u32 o, u32 p, u32 w, u32 h)
{ s_ew_n++; s_ew[0] = l; s_ew[1] = o; s_ew[2] = p; s_ew[3] = w; s_ew[4] = h; }

static u32 s_cw_n, s_cw_ea, s_cw_bytes;
static void copy_write_seen(u32 ea, u32 bytes) { s_cw_n++; s_cw_ea = ea; s_cw_bytes = bytes; }

#define IO_ADDR    0x00100000u      /* the FIFO's IO region (two pages) */
#define IO_SIZE    0x00200000u
#define CMD_SIZE   0x00010000u
#define LOCAL_BASE 0x01000000u      /* "local memory" in the test's guest VM */
#define LOCAL_SIZE 0x00400000u
#define MAIN_IO    0x00400000u      /* two main-memory IO pages ... */
#define MAIN_EA0   0x02000000u      /* ... at effective addresses that are */
#define MAIN_EA1   0x03000000u      /* not consecutive */
#define REGION     0x00010000u      /* bytes the model compares on each side */

static uint32_t g_heap = 0x00400000u;
static u32 host_alloc(u32 size, u32 align)
{
    if (!align) align = 4;
    g_heap = (g_heap + align - 1u) & ~(align - 1u);
    u32 r = g_heap;
    g_heap += size;
    return r;
}
static void gw32(uint32_t ea, uint32_t v)
{
    uint8_t* p = vm_base + ea;
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void host_w32(u32 ea, u32 v) { gw32(ea, v); }

static int fails;
static void check(int ok, const char* what)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    fails += !ok;
}

/* A guest byte at a located offset: main offsets go through the test's own
 * IO map, so the model does not share the code under test's translation. */
static u8* at(int local, u32 off)
{
    if (local) return vm_base + LOCAL_BASE + off;
    const u32 rel = off - MAIN_IO;
    return vm_base + (rel < 0x100000u ? MAIN_EA0 + rel : MAIN_EA1 + (rel - 0x100000u));
}

static void fill(int local, u32 off, u32 n, u32 seed)
{
    for (u32 i = 0; i < n; i++) *at(local, off + i) = (u8)(seed * 131u + i * 7u + (i >> 8));
}

/* One NV0039 copy, method by method as cellGcmSetTransferData + location emit it. */
static void nv0039(int in_local, u32 in_off, int out_local, u32 out_off,
                   s32 pin, s32 pout, u32 len, u32 count, u32 fmt)
{
    gcm_2d_method(1, 0x0184, in_local ? 0xFEED0000u : 0xFEED0001u);
    gcm_2d_method(1, 0x0188, out_local ? 0xFEED0000u : 0xFEED0001u);
    gcm_2d_method(1, 0x030C, in_off);
    gcm_2d_method(1, 0x0310, out_off);
    gcm_2d_method(1, 0x0314, (u32)pin);
    gcm_2d_method(1, 0x0318, (u32)pout);
    gcm_2d_method(1, 0x031C, len);
    gcm_2d_method(1, 0x0320, count);
    gcm_2d_method(1, 0x0324, fmt);
    gcm_2d_method(1, 0x0328, 0);
}

/* The rules, byte by byte: lines in order, each line read whole before it is
 * written (memmove), increments stepping single bytes, a zero pitch packed,
 * and a copy packed on both sides moved as one block (memmove). mem_l / mem_m
 * hold the bytes from local offset lbase / main offset mbase on. */
static void model(u8* mem_l, u32 lbase, u8* mem_m, u32 mbase, int in_local, u32 in_off,
                  int out_local, u32 out_off, s32 pin, s32 pout, u32 len, u32 count, u32 fmt)
{
    u32 ii = fmt & 0xFF, oi = (fmt >> 8) & 0xFF;
    if (!ii) ii = 1;
    if (!oi) oi = 1;
    if (!len || !count) return;
    if (!pin)  pin  = (s32)((len - 1) * ii + 1);
    if (!pout) pout = (s32)((len - 1) * oi + 1);
    u8* sm = in_local ? mem_l : mem_m;
    u8* dm = out_local ? mem_l : mem_m;
    const u32 sb = in_local ? lbase : mbase, db = out_local ? lbase : mbase;
    if (ii == 1 && oi == 1 && (u32)pin == len && (u32)pout == len) {
        u8* blk = malloc((size_t)len * count);
        for (u32 i = 0; i < len * count; i++) blk[i] = sm[in_off - sb + i];
        for (u32 i = 0; i < len * count; i++) dm[out_off - db + i] = blk[i];
        free(blk);
        return;
    }
    u8* line = malloc(len);
    for (u32 n = 0; n < count; n++) {
        const u32 so = in_off + n * (u32)pin, dof = out_off + n * (u32)pout;
        if (ii == 1 && oi == 1) {
            for (u32 i = 0; i < len; i++) line[i] = sm[so - sb + i];
            for (u32 i = 0; i < len; i++) dm[dof - db + i] = line[i];
        } else {
            for (u32 i = 0; i < len; i++) dm[dof - db + i * oi] = sm[so - sb + i * ii];
        }
    }
    free(line);
}

static u32 rng = 12345u;
static u32 rnd(u32 n) { rng = rng * 1103515245u + 12345u; return (rng >> 8) % n; }

static void test_nv0039_fixed(void)
{
    u8 exp[256];

    /* Pitch copy: 5 lines of 40 bytes, source pitch 64, destination pitch 128. */
    fill(1, 0x1000, 0x400, 1);
    memset(at(1, 0x8000), 0xEE, 0x400);
    nv0039(1, 0x1000, 1, 0x8000, 64, 128, 40, 5, 0x101);
    int ok = 1;
    for (u32 n = 0; n < 5; n++)
        for (u32 i = 0; i < 128; i++) {
            const u8 want = i < 40 ? *at(1, 0x1000 + n * 64 + i) : 0xEE;
            if (*at(1, 0x8000 + n * 128 + i) != want) ok = 0;
        }
    check(ok, "NV0039 pitch copy: 5 x 40 bytes, pitch 64 -> 128, gaps untouched");

    /* A packed block that overlaps itself forward: moved as memmove moves it. */
    for (u32 i = 0; i < 64; i++) *at(1, 0x2000 + i) = (u8)i;
    nv0039(1, 0x2000, 1, 0x2010, 16, 16, 16, 3, 0x101);
    ok = 1;
    for (u32 i = 0; i < 16; i++) ok &= *at(1, 0x2000 + i) == i;
    for (u32 i = 0; i < 48; i++) ok &= *at(1, 0x2010 + i) == i;
    check(ok, "NV0039 overlapping block (dst = src + 16, 3 x 16 packed) keeps the source order");

    /* ...and backward. */
    for (u32 i = 0; i < 64; i++) *at(1, 0x2100 + i) = (u8)i;
    nv0039(1, 0x2110, 1, 0x2100, 16, 16, 16, 3, 0x101);
    ok = 1;
    for (u32 i = 0; i < 48; i++) ok &= *at(1, 0x2100 + i) == i + 16;
    check(ok, "NV0039 overlapping block (dst = src - 16) shifts down intact");

    /* Zero line count / zero line length: nothing moves. */
    fill(1, 0x3000, 0x100, 2);
    memset(at(1, 0x3800), 0x5A, 0x100);
    nv0039(1, 0x3000, 1, 0x3800, 32, 32, 32, 0, 0x101);
    nv0039(1, 0x3000, 1, 0x3800, 32, 32, 0, 4, 0x101);
    ok = 1;
    for (u32 i = 0; i < 0x100; i++) ok &= *at(1, 0x3800 + i) == 0x5A;
    check(ok, "NV0039 zero line count or zero line length writes nothing");

    /* LINE_LENGTH longer than the destination pitch: each line's tail lies
     * under the next line's head, and the later line wins. */
    for (u32 i = 0; i < 0x100; i++) *at(1, 0x4000 + i) = (u8)(0x80 + i);
    memset(at(1, 0x4800), 0, 0x100);
    nv0039(1, 0x4000, 1, 0x4800, 16, 8, 12, 3, 0x101);
    memset(exp, 0, sizeof exp);
    for (u32 n = 0; n < 3; n++)
        for (u32 i = 0; i < 12; i++) exp[n * 8 + i] = (u8)(0x80 + n * 16 + i);
    check(memcmp(at(1, 0x4800), exp, 64) == 0,
          "NV0039 line length 12 > destination pitch 8: lines land in order, later over earlier");

    /* A negative destination pitch writes the lines bottom-up: a vertical flip. */
    for (u32 i = 0; i < 64; i++) *at(1, 0x5000 + i) = (u8)i;
    memset(at(1, 0x5800), 0, 0x100);
    nv0039(1, 0x5000, 1, 0x5800 + 3 * 16, 16, -16, 16, 4, 0x101);
    ok = 1;
    for (u32 n = 0; n < 4; n++)
        for (u32 i = 0; i < 16; i++) ok &= *at(1, 0x5800 + (3 - n) * 16 + i) == n * 16 + i;
    check(ok, "NV0039 negative destination pitch flips the lines");

    /* Zero pitches are packed. */
    for (u32 i = 0; i < 64; i++) *at(1, 0x6000 + i) = (u8)(0x40 + i);
    memset(at(1, 0x6800), 0, 0x100);
    nv0039(1, 0x6000, 1, 0x6800, 0, 0, 16, 4, 0x101);
    ok = 1;
    for (u32 i = 0; i < 64; i++) ok &= *at(1, 0x6800 + i) == 0x40 + i;
    for (u32 i = 64; i < 0x100; i++) ok &= *at(1, 0x6800 + i) == 0;
    check(ok, "NV0039 zero pitches copy packed lines");

    /* FORMAT: source increment 4, destination increment 1 -- one byte of
     * each 32-bit texel gathered into a packed line. */
    for (u32 i = 0; i < 64; i++) *at(1, 0x7000 + i) = (u8)i;
    memset(at(1, 0x7800), 0xCC, 0x40);
    nv0039(1, 0x7000, 1, 0x7800, 64, 16, 16, 1, 0x0104);
    ok = 1;
    for (u32 i = 0; i < 16; i++) ok &= *at(1, 0x7800 + i) == i * 4;
    for (u32 i = 16; i < 0x40; i++) ok &= *at(1, 0x7800 + i) == 0xCC;
    check(ok, "NV0039 format in 4 / out 1 gathers every fourth byte");

    /* ...source 1, destination 2: scattered into every other byte. */
    memset(at(1, 0x7900), 0xCC, 0x40);
    nv0039(1, 0x7000, 1, 0x7900, 16, 32, 8, 2, 0x0201);
    ok = 1;
    for (u32 n = 0; n < 2; n++)
        for (u32 i = 0; i < 32; i++) {
            const u8 want = (i & 1) || i >= 16 ? 0xCC : (u8)(n * 16 + i / 2);
            ok &= *at(1, 0x7900 + n * 32 + i) == want;
        }
    check(ok, "NV0039 format in 1 / out 2 scatters into every other byte, 2 lines");

    /* A copy that would run past the end of local memory writes nothing. */
    memset(at(1, LOCAL_SIZE - 0x100), 0x11, 0x100);
    nv0039(1, 0x7000, 1, LOCAL_SIZE - 0x10, 0x40, 0x40, 0x20, 1, 0x101);
    ok = 1;
    for (u32 i = 0; i < 0x100; i++) ok &= *at(1, LOCAL_SIZE - 0x100 + i) == 0x11;
    check(ok, "NV0039 copy past the end of local memory is left out");
}

static void test_nv0039_main_and_hooks(void)
{
    /* Main -> local across the IO page boundary, whose two pages are 16 MB apart. */
    const u32 src = MAIN_IO + 0x100000u - 0x30u;
    fill(0, src, 0x100, 9);
    memset(at(1, 0x9000), 0, 0x200);
    nv0039(0, src, 1, 0x9000, 0x40, 0x40, 0x40, 3, 0x101);
    int ok = 1;
    for (u32 i = 0; i < 0xC0; i++) ok &= *at(1, 0x9000 + i) == *at(0, src + i);
    check(ok, "NV0039 main -> local: lines across non-consecutive IO pages read from both");

    /* Local -> main across it, strided. */
    fill(1, 0xA000, 0x100, 10);
    const u32 dst = MAIN_IO + 0x100000u - 0x11u;
    for (u32 i = 0; i < 0x100; i++) *at(0, dst - 0x40 + i) = 0x77;   /* byte by byte: two pages */
    nv0039(1, 0xA000, 0, dst, 0x10, 0x40, 0x10, 2, 0x0201);
    ok = 1;
    for (u32 n = 0; n < 2; n++)
        for (u32 i = 0; i < 0x20; i++) {
            const u8 want = (i & 1) ? 0x77 : *at(1, 0xA000 + n * 0x10 + i / 2);
            ok &= *at(0, dst + n * 0x40 + i) == want;
        }
    check(ok, "NV0039 local -> main with out increment 2 across the IO page boundary");

    /* The renderers are told: the destination extent before the write, the
     * draw engine the source before and the destination after. */
    cellGcm_copy_write_observer = copy_write_seen;
    s_engine_on = 1; s_er_n = s_ew_n = 0; s_cw_n = 0;
    nv0039(1, 0xB000, 1, 0xC000, 0x100, 0x200, 0x40, 4, 0x101);
    check(s_cw_n == 1 && s_cw_ea == LOCAL_BASE + 0xC000 && s_cw_bytes == 3 * 0x200 + 0x40,
          "NV0039 tells the copy-write observer the destination's first-to-last line extent");
    check(s_er_n == 1 && s_er[0] == RSX_LOCATION_LOCAL && s_er[1] == 0xB000 && s_er[2] == 0x100 &&
          s_er[3] == 0x10 && s_er[4] == 4, "NV0039 asks the draw engine for the source rectangle first");
    check(s_ew_n == 1 && s_ew[0] == RSX_LOCATION_LOCAL && s_ew[1] == 0xC000 && s_ew[2] == 0x200 &&
          s_ew[3] == 0x10 && s_ew[4] == 4, "NV0039 hands the draw engine the written rectangle after");
    s_er_n = s_ew_n = 0;
    nv0039(1, 0xB000, 1, 0xC000, 0x100, 0x200, 0x40, 4, 0x0104);
    check(s_er_n == 0 && s_ew_n == 0, "NV0039 with a byte increment is not a pixel rectangle for the engine");
    s_engine_on = 0;
    cellGcm_copy_write_observer = NULL;
}

static void test_nv0039_sweep(void)
{
    u8* ml = malloc(REGION);
    u8* mm = malloc(REGION);
    int bad = 0, runs = 0;
    for (int t = 0; t < 400; t++) {
        const int il = (int)rnd(2), ol = (int)rnd(2);
        const u32 fmts[] = { 0x101, 0x101, 0x101, 0x102, 0x104, 0x201, 0x401, 0x202, 0x402 };
        const u32 fmt = fmts[rnd(9)];
        const u32 len = rnd(5) == 0 ? 0 : 1 + rnd(96);
        const u32 count = rnd(9) == 0 ? 0 : 1 + rnd(12);
        const s32 pitches[] = { 0, (s32)len, 64, 100, 128, 7, -64, -100 };
        const s32 pin = pitches[rnd(8)], pout = pitches[rnd(8)];
        /* main offsets sit around the IO page boundary; everything stays inside REGION */
        const u32 lb = 0x2000, mb = MAIN_IO + 0x100000u - 0x2000u;
        const u32 in_off  = (il ? lb : mb) + rnd(0x3000);
        const u32 out_off = (ol ? lb : mb) + rnd(0x3000);
        const u32 l0 = lb - 0x2000, m0 = mb - 0x2000;
        for (u32 i = 0; i < REGION; i++) { *at(1, l0 + i) = (u8)rnd(256); *at(0, m0 + i) = (u8)rnd(256); }
        for (u32 i = 0; i < REGION; i++) { ml[i] = *at(1, l0 + i); mm[i] = *at(0, m0 + i); }
        model(ml, l0, mm, m0, il, in_off, ol, out_off, pin, pout, len, count, fmt);
        nv0039(il, in_off, ol, out_off, pin, pout, len, count, fmt);
        int same = 1;
        for (u32 i = 0; i < REGION; i++) same &= ml[i] == *at(1, l0 + i) && mm[i] == *at(0, m0 + i);
        if (!same && bad++ < 4)
            printf("  mismatch: %s 0x%X -> %s 0x%X pitch %d/%d len %u count %u fmt 0x%X\n",
                   il ? "L" : "M", in_off, ol ? "L" : "M", out_off, pin, pout, len, count, fmt);
        runs++;
    }
    char what[96];
    snprintf(what, sizeof what, "NV0039 matches the byte model over %d random copies (%d differ)", runs, bad);
    check(bad == 0, what);
    free(ml); free(mm);
}

/* A FIFO method header: count words from method on subchannel subch, incrementing. */
static u32 hdr(u32 subch, u32 method, u32 count) { return (count << 18) | (subch << 13) | method; }

static u32 s_put;
static void emit(u32 w) { gw32(IO_ADDR + s_put, w); s_put += 4; }
static void run_fifo(void)
{
    const uint32_t ctrl = (uint32_t)(uintptr_t)cellGcmGetControlRegister();
    vm_write32(ctrl + 0, s_put);
    cellGcm_rsx_process_fifo();
}
/* cellGcmSetTransferLocation + cellGcmSetTransferData, as libgcm emits them. */
static void emit_transfer(u32 in_off, u32 out_off, u32 pin, u32 pout, u32 len, u32 count)
{
    emit(hdr(1, 0x0184, 2)); emit(0xFEED0000u); emit(0xFEED0000u);
    emit(hdr(1, 0x030C, 8));
    emit(in_off); emit(out_off); emit(pin); emit(pout); emit(len); emit(count); emit(0x101); emit(0);
}

static void test_nv0039_fifo(void)
{
    const uint32_t ctrl = (uint32_t)(uintptr_t)cellGcmGetControlRegister();
    s_fifo_getoff = 0; s_put = 0;
    vm_write32(ctrl + 4, 0);

    /* By default (GCM_NV0039_SNIFF unset) and no SET_OBJECT seen, subchannel 1
     * is NV4097 as before the 2D engine existed: an eight-word run at 0x030C
     * (here ALPHA_REF..STENCIL_TEST_ENABLE from a title's state writer) is 3D
     * state, delivered whole, and nothing is copied. */
    fill(1, 0xD000, 0x100, 21);
    memset(at(1, 0xE000), 0, 0x100);
    unsetenv("GCM_NV0039_SNIFF");
    s_nv0039_sniff = -1;
    s_3d_n = 0;
    emit_transfer(0xD000, 0xE000, 0x20, 0x20, 0x20, 4);
    run_fifo();
    {
        int untouched = 1, as3d = 0;
        for (u32 i = 0; i < 0x80; i++) untouched &= *at(1, 0xE000 + i) == 0;
        for (u32 i = 0; i < s_3d_n && i < 64; i++) as3d += s_3d_m[i] >= 0x030C && s_3d_m[i] <= 0x0328;
        check(untouched && as3d == 8 && s_fifo_getoff == s_put,
              "FIFO: by default an unbound subchannel 1's 0x030C run is NV4097 state, not a copy");
    }

    /* GCM_NV0039_SNIFF=1, no SET_OBJECT seen: the eight-word run is a copy,
     * the 3D path sees none of it. */
    setenv("GCM_NV0039_SNIFF", "1", 1);
    s_nv0039_sniff = -1;
    s_3d_n = 0;
    emit_transfer(0xD000, 0xE000, 0x20, 0x20, 0x20, 4);
    run_fifo();
    check(memcmp(at(1, 0xD000), at(1, 0xE000), 0x80) == 0 && s_fifo_getoff == s_put,
          "FIFO: cellGcmSetTransferData's run on subchannel 1 copies");
    int leaked = 0;
    for (u32 i = 0; i < s_3d_n && i < 64; i++) leaked |= s_3d_m[i] >= 0x030C && s_3d_m[i] <= 0x0328;
    check(!leaked, "FIFO: none of its words reach the NV4097 state");

    /* Subchannels 0 and 1 bound to the same object: subchannel 1 is NV4097. */
    memset(at(1, 0xE000), 0, 0x100);
    emit(hdr(0, 0, 1)); emit(0x31337000u);
    emit(hdr(1, 0, 1)); emit(0x31337000u);
    s_3d_n = 0;
    emit_transfer(0xD000, 0xE000, 0x20, 0x20, 0x20, 4);
    run_fifo();
    int zero = 1;
    for (u32 i = 0; i < 0x80; i++) zero &= *at(1, 0xE000 + i) == 0;
    int to3d = 0;
    for (u32 i = 0; i < s_3d_n && i < 64; i++) to3d += s_3d_m[i] >= 0x030C && s_3d_m[i] <= 0x0328;
    check(zero && to3d == 8, "FIFO: with subchannel 1 bound to the 3D object the run is NV4097 state");

    /* Bound to a different object: NV0039, any method order (here the
     * trigger's parameters written one at a time). */
    emit(hdr(1, 0, 1)); emit(0x31337303u);
    emit(hdr(1, 0x0184, 2)); emit(0xFEED0000u); emit(0xFEED0000u);
    emit(hdr(1, 0x030C, 1)); emit(0xD000);
    emit(hdr(1, 0x0310, 1)); emit(0xE000);
    emit(hdr(1, 0x0314, 5)); emit(0x10); emit(0x10); emit(0x10); emit(8); emit(0x101);
    emit(hdr(1, 0x0328, 1)); emit(0);
    run_fifo();
    check(memcmp(at(1, 0xD000), at(1, 0xE000), 0x80) == 0,
          "FIFO: with subchannel 1 bound to another object every NV0039 method is honoured");
    /* Back to libgcm's default reading for later tests. */
    memset(s_subch_obj_seen, 0, sizeof s_subch_obj_seen);
}

/* NV309E + NV3089, method by method. */
static void nv309e_setup(u32 subch, u32 surf_fmt, u32 l2w, u32 l2h, u32 off)
{
    gcm_2d_method(subch, 0x0184, 0xFEED0000u);
    gcm_2d_method(subch, 0x0300, (l2h << 24) | (l2w << 16) | surf_fmt);
    gcm_2d_method(subch, 0x0304, off);
}
static void nv3089(u32 surface, u32 fmt, u32 clip_pt, u32 clip_sz, u32 out_pt, u32 out_sz,
                   u32 scale, u32 in_w, u32 in_h, u32 in_pitch, u32 in_off, u32 uv)
{
    gcm_2d_method(6, 0x0184, 0xFEED0000u);
    gcm_2d_method(6, 0x0198, surface);
    gcm_2d_method(6, 0x0300, fmt);
    gcm_2d_method(6, 0x0304, 3);                     /* SRCCOPY */
    gcm_2d_method(6, 0x0308, clip_pt);
    gcm_2d_method(6, 0x030C, clip_sz);
    gcm_2d_method(6, 0x0310, out_pt);
    gcm_2d_method(6, 0x0314, out_sz);
    gcm_2d_method(6, 0x0318, scale << 20);
    gcm_2d_method(6, 0x031C, scale << 20);
    gcm_2d_method(6, 0x0400, (in_h << 16) | in_w);
    gcm_2d_method(6, 0x0404, (1u << 16) | in_pitch);
    gcm_2d_method(6, 0x0408, in_off);
    gcm_2d_method(6, 0x040C, uv);                    /* trigger */
}

static u32 pix(u32 x, u32 y) { return 0xA0000000u | (y << 12) | x; }

static void test_nv309e(void)
{
    int ok = 1;
    for (u32 lw = 0; lw <= 6; lw++)
        for (u32 lh = 0; lh <= 6; lh++)
            for (u32 y = 0; y < (1u << lh); y++)
                for (u32 x = 0; x < (1u << lw); x++)
                    ok &= nv309e_swz(x, y, lw, lh) == rsx_swizzle_offset(x, y, lw, lh);
    check(ok, "NV309E Morton offsets agree with rsx_swizzle_offset for every 1..64 x 1..64 surface");

    /* A 64x64 A8R8G8B8 linear source. */
    const u32 SRC = 0x20000, SRC_PITCH = 64 * 4, SURF = 0x40000;
    for (u32 y = 0; y < 64; y++)
        for (u32 x = 0; x < 64; x++) vm_write32(LOCAL_BASE + SRC + y * SRC_PITCH + x * 4, pix(x, y));

    /* Whole 16x8 surface, 1:1, NV309E on subchannel 4. */
    memset(at(1, SURF), 0, 0x10000);
    nv309e_setup(4, 0xA, 4, 3, SURF);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 3, 0, (8u << 16) | 16u, 0, (8u << 16) | 16u, 1, 64, 64, SRC_PITCH, SRC, 0);
    ok = 1;
    for (u32 y = 0; y < 8; y++)
        for (u32 x = 0; x < 16; x++)
            ok &= vm_read32(LOCAL_BASE + SURF + rsx_swizzle_offset(x, y, 4, 3) * 4) == pix(x, y);
    check(ok, "NV3089 -> NV309E: a 16x8 A8R8G8B8 surface written in Morton order");

    /* A 2:1 downscale into an 8x8 surface, from source texel (4, 2). */
    memset(at(1, SURF), 0, 0x10000);
    nv309e_setup(4, 0xA, 3, 3, SURF);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 3, 0, 0, 0, (8u << 16) | 8u, 2, 64, 64, SRC_PITCH, SRC,
           ((2u << 4) << 16) | (4u << 4));
    ok = 1;
    for (u32 y = 0; y < 8; y++)
        for (u32 x = 0; x < 8; x++)
            ok &= vm_read32(LOCAL_BASE + SURF + rsx_swizzle_offset(x, y, 3, 3) * 4) == pix(4 + 2 * x, 2 + 2 * y);
    check(ok, "NV3089 -> NV309E: 2:1 scaled from a texel origin, point sampled");

    /* A 6x3 block at (5, 2) of a 16x16 surface, clipped to x < 9, nothing else touched. */
    memset(at(1, SURF), 0, 0x10000);
    nv309e_setup(4, 0xA, 4, 4, SURF);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 3, 0, (16u << 16) | 9u, (2u << 16) | 5u, (3u << 16) | 6u, 1,
           64, 64, SRC_PITCH, SRC, 0);
    ok = 1;
    for (u32 y = 0; y < 16; y++)
        for (u32 x = 0; x < 16; x++) {
            const int in = x >= 5 && x < 9 && y >= 2 && y < 5;
            const u32 want = in ? pix(x - 5, y - 2) : 0u;
            ok &= vm_read32(LOCAL_BASE + SURF + rsx_swizzle_offset(x, y, 4, 4) * 4) == want;
        }
    check(ok, "NV3089 -> NV309E: output point, clip and surface bound the texels written");

    /* An output larger than the surface stops at its edge (8x4 surface, 16x16 blit). */
    memset(at(1, SURF), 0, 0x10000);
    nv309e_setup(4, 0xA, 3, 2, SURF);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 3, 0, 0, 0, (16u << 16) | 16u, 1, 64, 64, SRC_PITCH, SRC, 0);
    ok = 1;
    for (u32 i = 8 * 4 * 4; i < 0x1000; i++) ok &= *at(1, SURF + i) == 0;
    check(ok, "NV3089 -> NV309E: nothing past the swizzled surface's 8x4 texels");

    /* R5G6B5 into an R5G6B5 surface: two bytes per texel, verbatim. */
    const u32 SRC16 = 0x30000;
    for (u32 y = 0; y < 8; y++)
        for (u32 x = 0; x < 8; x++) vm_write16(LOCAL_BASE + SRC16 + y * 16 + x * 2, (u16)(y * 8 + x + 0x100));
    memset(at(1, SURF), 0, 0x10000);
    nv309e_setup(4, 0x4, 3, 3, SURF);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 7, 0, 0, 0, (8u << 16) | 8u, 1, 8, 8, 16, SRC16, 0);
    ok = 1;
    for (u32 y = 0; y < 8; y++)
        for (u32 x = 0; x < 8; x++)
            ok &= vm_read16(LOCAL_BASE + SURF + rsx_swizzle_offset(x, y, 3, 3) * 2) == y * 8 + x + 0x100;
    for (u32 i = 128; i < 256; i++) ok &= *at(1, SURF + i) == 0;
    check(ok, "NV3089 -> NV309E: R5G6B5, two bytes a texel");

    /* NV309E on subchannel 5 and no SET_CONTEXT_SURFACE (an older capture's
     * shape): still the swizzled surface when the blit is its exact size. */
    memset(at(1, SURF), 0, 0x10000);
    s_nv309e.active = 0;
    nv309e_setup(5, 0xA, 2, 2, SURF);
    nv3089(0, 3, 0, 0, 0, (4u << 16) | 4u, 1, 64, 64, SRC_PITCH, SRC, 0);
    ok = 1;
    for (u32 y = 0; y < 4; y++)
        for (u32 x = 0; x < 4; x++)
            ok &= vm_read32(LOCAL_BASE + SURF + rsx_swizzle_offset(x, y, 2, 2) * 4) == pix(x, y);
    check(ok, "NV3089 -> NV309E without SET_CONTEXT_SURFACE: the exact-size reading still holds");

    /* SET_CONTEXT_SURFACE = the 2D surface: linear into NV3062's destination,
     * even with NV309E state set and the blit its exact size. */
    const u32 LIN = 0x50000;
    memset(at(1, SURF), 0, 0x100);
    memset(at(1, LIN), 0, 0x400);
    gcm_2d_method(3, 0x0188, 0xFEED0000u);
    gcm_2d_method(3, 0x0300, 0xA);
    gcm_2d_method(3, 0x0304, (64u << 16) | 64u);
    gcm_2d_method(3, 0x030C, LIN);
    nv3089(GCM_CONTEXT_SURFACE2D, 3, 0, 0, 0, (4u << 16) | 4u, 1, 64, 64, SRC_PITCH, SRC, 0);
    ok = 1;
    for (u32 y = 0; y < 4; y++)
        for (u32 x = 0; x < 4; x++) ok &= vm_read32(LOCAL_BASE + LIN + y * 64 + x * 4) == pix(x, y);
    for (u32 i = 0; i < 0x40; i++) ok &= *at(1, SURF + i) == 0;
    check(ok, "NV3089 with the 2D surface handle writes linearly, not into NV309E");

    /* The swizzled surface handle but no NV309E SET_FORMAT ever seen (NV309E
     * bound where gcm_2d_method does not look for it): nothing is written at
     * NV309E's offset 0 -- the old reading, a linear blit, applies. */
    s_nv309e.active = 0; s_nv309e.fmt = 0; s_nv309e.offset = 0;
    const u32 sentinel = vm_read32(LOCAL_BASE + 0);
    vm_write32(LOCAL_BASE + 0, 0x5A5A5A5Au);
    memset(at(1, LIN), 0, 0x400);
    nv3089(GCM_CONTEXT_SWIZZLE2D, 3, 0, 0, 0, (4u << 16) | 4u, 1, 64, 64, SRC_PITCH, SRC, 0);
    ok = vm_read32(LOCAL_BASE + 0) == 0x5A5A5A5Au;
    for (u32 y = 0; y < 4; y++)
        for (u32 x = 0; x < 4; x++) ok &= vm_read32(LOCAL_BASE + LIN + y * 64 + x * 4) == pix(x, y);
    vm_write32(LOCAL_BASE + 0, sentinel);
    check(ok, "NV3089 with the swizzle handle and no NV309E state: linear, local offset 0 untouched");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    /* cellGcmInit keeps its HLE data at ppu_hle_inject_base: the VM reaches past it. */
    const uint32_t vm_size = ppu_hle_inject_base + 0x10000u;
    vm_base = (uint8_t*)calloc(1, vm_size);
    if (!vm_base) { puts("FAIL: guest VM alloc"); return 1; }
    ppu_vm_size = vm_size;

    u32 ctx_out = host_alloc(4, 4);
    (void)cellGcmSetupContext(ctx_out, CMD_SIZE, IO_SIZE, IO_ADDR, host_alloc, host_w32);
    s_config.localAddress = LOCAL_BASE;
    s_config.localSize    = LOCAL_SIZE;
    if (cellGcmMapEaIoAddress(MAIN_EA0, MAIN_IO, 0x100000u) != CELL_OK ||
        cellGcmMapEaIoAddress(MAIN_EA1, MAIN_IO + 0x100000u, 0x100000u) != CELL_OK) {
        puts("FAIL: IO map");
        return 1;
    }

    test_nv0039_fixed();
    test_nv0039_main_and_hooks();
    test_nv0039_sweep();
    test_nv0039_fifo();
    test_nv309e();

    printf("[rsx_2d_transfer] %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    free(vm_base);
    return fails ? 1 : 0;
}
