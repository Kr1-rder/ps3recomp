/* test_spu_interp_isa.c -- SPU interpreter conformance, no RPCS3 tree needed.
 *
 * 1. Hand-computed vectors: instruction words executed by the real interpreter (spu_interp_run
 *    from local store, ending at a `stop`), results compared with literal expectations worked
 *    out from the Cell SPU ISA (v1.2 + the Cell BE double-precision compare/test additions).
 *    Covers each format and every instruction class the interpreter has to get right on its
 *    own: double precision (dfa/dfs/dfm/dfma/dfms/dfnms/dfnma, the four compares, dftsv,
 *    fesd/frds), the scaled conversions (cflts/cfltu/csflt/cuflt, round toward zero and
 *    saturation), the accumulator RR forms (mpyhha/mpyhhau/addx/sfx/cgx/bgx), orx, shufb's
 *    special control bytes, the no-op/hint/sync family, fscrrd/fscrwr and mfspr/mtspr,
 *    stop/stopd codes, channels, the indirect branches (iret, bisled, biz/binz/bihz/bihnz,
 *    the E/D interrupt bits), the halts, and a word no SPU runs.
 *
 * 2. LIFTED_CASES_INC (built by tools/test_spu_interp_isa.py): every SPU ISA instruction,
 *    many register/immediate encodings each, lifted one word at a time by tools/spu_lifter.py.
 *    Each case runs through spu_step and through its lifted C on the same random register file
 *    (integer, single and double special values) and the two must agree bit for bit: all 128
 *    registers, local store, next pc, stop/halt state, stop code, int_enable and the channel
 *    calls. The case's mnemonic is also checked against the interpreter's own decode.
 */
#include "../spu_interp.c"   /* spu_step / spu_decode1 are static */
#undef A
#undef B
#undef T
#undef I
#undef DST
#undef DSTC
#undef PREF
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- runtime stubs (the interpreter and the lifted cases link against these) ---- */
static uint32_t g_ch_n, g_ch_last, g_ch_cnt;
static u128 g_ch_val;
u128 spu_rdch(spu_context* c, uint32_t ch) { (void)c; g_ch_last = ch; g_ch_n++; return g_ch_val; }
void spu_wrch(spu_context* c, uint32_t ch, u128 v) { (void)c; g_ch_last = ch; g_ch_n++; g_ch_val = v; }
uint32_t spu_rchcnt(spu_context* c, uint32_t ch) { (void)c; g_ch_last = ch; g_ch_n++; return g_ch_cnt; }
int g_spu_ls_watch_n, g_spu_ls_probe, g_wws_read_probe, g_wws_code_probe, g_spu_smc_watch, g_spu_ls_dbg;
spu_lifted_fn spu_lifted_lookup(const spu_context* c, uint32_t a) { (void)c; (void)a; return 0; }
int (*g_spu_lv2_stop_hook)(spu_context*) = 0;
void spu_spurs_taskset_syscall(spu_context* c) { (void)c; }
void spu_trace_pc(spu_context* c, uint32_t pc) { (void)c; (void)pc; }
uint8_t* vm_base = 0;
void spu_ls_watch_slow(uint32_t l, int w, const uint8_t* p, uint32_t pc, uint32_t lr) {
    (void)l; (void)w; (void)p; (void)pc; (void)lr;
}
SPU_THREAD_LOCAL void (*g_spu_trampoline_fn)(spu_context*) = 0;
static uint32_t g_lc_target; static int g_lc_called;
void spu_indirect_branch(spu_context* c) { g_lc_called = 1; g_lc_target = c->pc & 0x3FFFC; }
void spu_stop(spu_context* c) { (void)c; }
void spu_halt(spu_context* c) { (void)c; }
void spu_drain_call(spu_context* c, uint32_t r) { (void)c; (void)r; }
void spu_img_restore(spu_context* c, int32_t sv) { (void)c; (void)sv; }
/* SPU_DIRECT / SPU_IJMP_LOCAL (spu_context.h): off, so every cross-function transfer of a lifted
 * case takes the trampoline and the harness reads the target from ctx->pc */
volatile int g_spu_direct = 0, g_spu_ijmp_local = 0;
uint8_t g_spu_stack_reset_hint[1024];
int spu_ijmp_shadow(spu_context* c, uint32_t pc, void (*fn)(spu_context*)) { (void)c; (void)pc; (void)fn; return 0; }
#ifdef LIFTED_CASES_INC
#include LIFTED_CASES_INC     /* g_lc_cases[] {insn, pc, fn, name}, LC_NCASES */
#endif

static spu_context g_ctx;
static long g_fail, g_checks;

/* ======================================================================================== */
/* 1. hand-computed vectors                                                                  */
/* ======================================================================================== */
static void put32(uint32_t lsa, uint32_t w) {
    uint8_t* p = g_ctx.ls + (lsa & SPU_LS_MASK);
    p[0] = (uint8_t)(w >> 24); p[1] = (uint8_t)(w >> 16); p[2] = (uint8_t)(w >> 8); p[3] = (uint8_t)w;
}
static void setw(int r, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3) {
    g_ctx.gpr[r]._u32[0] = w0; g_ctx.gpr[r]._u32[1] = w1; g_ctx.gpr[r]._u32[2] = w2; g_ctx.gpr[r]._u32[3] = w3;
}
static void setd(int r, uint64_t d0, uint64_t d1) {
    setw(r, (uint32_t)(d0 >> 32), (uint32_t)d0, (uint32_t)(d1 >> 32), (uint32_t)d1);
}
static void reset(void) {
    for (int r = 0; r < 128; r++) setw(r, 0xDEAD0000u | (uint32_t)r, 0xBEEF0000u | (uint32_t)r, 0x5A5A5A5Au, 0xA5A5A5A5u);
    memset(g_ctx.ls, 0, SPU_LS_SIZE);
    g_ctx.srr0 = 0; g_ctx.event_status = 0; g_ctx.event_mask = 0; g_ctx.int_enable = 0;
    g_ctx.irq_saved = 0; g_ctx.stop_code = 0; g_ctx.image_id = -1;   /* pure interpretation */
    g_ch_n = 0; g_ch_last = ~0u; g_ch_cnt = 0; memset(&g_ch_val, 0, sizeof g_ch_val);
}
/* Run `insn` at 0x100 followed by `stop 0`; returns the stop code. */
static uint32_t run1(uint32_t insn) {
    put32(0x100, insn); put32(0x104, 0x00000000u);
    return spu_interp_run(&g_ctx, 0x100);
}
static void check(const char* what, int ok) {
    g_checks++;
    if (!ok) { g_fail++; printf("FAIL %s\n", what); }
}
static void check_w(const char* what, int r, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3) {
    const u128 v = g_ctx.gpr[r];
    const int ok = v._u32[0] == w0 && v._u32[1] == w1 && v._u32[2] == w2 && v._u32[3] == w3;
    g_checks++;
    if (!ok) {
        g_fail++;
        printf("FAIL %s: r%d = %08X %08X %08X %08X, want %08X %08X %08X %08X\n", what, r,
               v._u32[0], v._u32[1], v._u32[2], v._u32[3], w0, w1, w2, w3);
    }
}
static void check_d(const char* what, int r, uint64_t d0, uint64_t d1) {
    check_w(what, r, (uint32_t)(d0 >> 32), (uint32_t)d0, (uint32_t)(d1 >> 32), (uint32_t)d1);
}
/* the normal end: the stop after the instruction, at 0x104, ran */
static void check_fell_through(const char* what) {
    char b[96]; snprintf(b, sizeof b, "%s: ran on to the stop at 0x104", what);
    check(b, g_ctx.status == SPU_STATUS_STOPPED_BY_STOP && g_ctx.pc == 0x108 && g_ctx.stop_code == 0);
}

/* encoders (fields as in the SPU ISA; RRR: rt is the destination, rc the third source) */
static uint32_t RR(uint32_t op, int rb, int ra, int rt) { return op << 21 | (uint32_t)rb << 14 | (uint32_t)ra << 7 | (uint32_t)rt; }
static uint32_t RRR(uint32_t op, int rt, int rb, int ra, int rc) { return op << 28 | (uint32_t)rt << 21 | (uint32_t)rb << 14 | (uint32_t)ra << 7 | (uint32_t)rc; }
static uint32_t RI7(uint32_t op, int i7, int ra, int rt) { return op << 21 | ((uint32_t)i7 & 0x7F) << 14 | (uint32_t)ra << 7 | (uint32_t)rt; }
static uint32_t RI8(uint32_t op, int i8, int ra, int rt) { return op << 22 | ((uint32_t)i8 & 0xFF) << 14 | (uint32_t)ra << 7 | (uint32_t)rt; }
static uint32_t RI10(uint32_t op, int i10, int ra, int rt) { return op << 24 | ((uint32_t)i10 & 0x3FF) << 14 | (uint32_t)ra << 7 | (uint32_t)rt; }
static uint32_t RI16(uint32_t op, int i16, int rt) { return op << 23 | ((uint32_t)i16 & 0xFFFF) << 7 | (uint32_t)rt; }
static uint32_t RI18(uint32_t op, uint32_t i18, int rt) { return op << 25 | (i18 & 0x3FFFF) << 7 | (uint32_t)rt; }

/* doubles used below */
#define D_1     0x3FF0000000000000ull
#define D_1_5   0x3FF8000000000000ull
#define D_2     0x4000000000000000ull
#define D_2_25  0x4002000000000000ull
#define D_3     0x4008000000000000ull
#define D_3_75  0x400E000000000000ull
#define D_5     0x4014000000000000ull
#define D_7     0x401C000000000000ull
#define D_0_5   0x3FE0000000000000ull
#define D_M1    0xBFF0000000000000ull
#define D_M2    0xC000000000000000ull
#define D_M3    0xC008000000000000ull
#define D_M5    0xC014000000000000ull
#define D_M6    0xC018000000000000ull
#define D_M7    0xC01C000000000000ull
#define D_P0    0x0000000000000000ull
#define D_M0    0x8000000000000000ull
#define D_INF   0x7FF0000000000000ull
#define D_MINF  0xFFF0000000000000ull
#define D_QNAN  0x7FF8000000000000ull
#define D_SNAN  0x7FF0000000000001ull
#define D_DEN   0x0000000000000001ull
#define D_MDEN  0x800FFFFFFFFFFFFFull
#define D_BIG   0x7FE1CCF385EBC8A0ull   /* 1e308 */
#define D_2P1000 0x7E70000000000000ull  /* 2^1000 */

static void test_double(void) {
    reset(); setd(3, D_1_5, D_BIG); setd(4, D_2_25, D_BIG);
    run1(RR(0x2CC, 4, 3, 5)); check_d("dfa 1.5+2.25, 1e308+1e308 (overflow -> +inf)", 5, D_3_75, D_INF); check_fell_through("dfa");
    reset(); setd(3, D_1, D_SNAN); setd(4, D_0_5, D_1);
    run1(RR(0x2CD, 4, 3, 5)); check_d("dfs 1-0.5, NaN-1 (default QNaN)", 5, D_0_5, D_QNAN);
    reset(); setd(3, D_3, D_DEN); setd(4, D_M2, D_2P1000);
    run1(RR(0x2CE, 4, 3, 5)); check_d("dfm 3*-2, denormal*2^1000 (denormal operand reads as 0)", 5, D_M6, D_P0);
    /* the fused family: rt is the addend and the destination */
    reset(); setd(3, D_2, D_1); setd(4, D_3, D_1); setd(5, D_1, D_M1);
    run1(RR(0x35C, 4, 3, 5)); check_d("dfma 2*3+1, 1*1+(-1)", 5, D_7, D_P0);
    reset(); setd(3, D_2, D_1); setd(4, D_3, D_1); setd(5, D_1, D_1);
    run1(RR(0x35D, 4, 3, 5)); check_d("dfms 2*3-1, 1*1-1", 5, D_5, D_P0);
    reset(); setd(3, D_2, D_1); setd(4, D_3, D_1); setd(5, D_1, D_1);
    run1(RR(0x35E, 4, 3, 5)); check_d("dfnms -(2*3-1), -(1*1-1) = -0", 5, D_M5, D_M0);
    reset(); setd(3, D_2, D_1); setd(4, D_3, D_1); setd(5, D_1, D_M1);
    run1(RR(0x35F, 4, 3, 5)); check_d("dfnma -(2*3+1), -(1*1-1) = -0", 5, D_M7, D_M0);
    /* fused: (1+2^-52)*(1-2^-53) - 1 = 2^-53 - 2^-105 exactly; rounding the product first gives 0 */
    reset(); setd(3, 0x3FF0000000000001ull, D_1); setd(4, 0x3FEFFFFFFFFFFFFFull, D_1); setd(5, D_1, D_1);
    run1(RR(0x35D, 4, 3, 5)); check_d("dfms single rounding: (1+2^-52)(1-2^-53)-1", 5, 0x3C9FFFFFFFFFFFFEull, D_P0);
    /* compares */
    reset(); setd(3, D_1, D_SNAN); setd(4, D_1, D_SNAN);
    run1(RR(0x3C3, 4, 3, 5)); check_d("dfceq 1==1, NaN==NaN", 5, ~0ull, 0);
    reset(); setd(3, D_P0, D_1); setd(4, D_M0, D_2);
    run1(RR(0x3C3, 4, 3, 5)); check_d("dfceq +0==-0, 1==2", 5, ~0ull, 0);
    reset(); setd(3, D_2, D_M1); setd(4, D_1, D_1);
    run1(RR(0x2C3, 4, 3, 5)); check_d("dfcgt 2>1, -1>1", 5, ~0ull, 0);
    reset(); setd(3, D_M2, D_1); setd(4, D_2, D_2);
    run1(RR(0x3CB, 4, 3, 5)); check_d("dfcmeq |-2|==|2|, |1|==|2|", 5, ~0ull, 0);
    reset(); setd(3, D_M3, D_1); setd(4, D_2, D_M2);
    run1(RR(0x2CB, 4, 3, 5)); check_d("dfcmgt |-3|>|2|, |1|>|-2|", 5, ~0ull, 0);
    /* dftsv: I7 sits in the RB field. 0x40 NaN, 0x20 +inf, 0x10 -inf, 0x08 +0, 0x04 -0,
     * 0x02 +denormal, 0x01 -denormal */
    reset(); setd(3, D_QNAN, D_INF); run1(RR(0x3BF, 0x40, 3, 5)); check_d("dftsv NaN?", 5, ~0ull, 0);
    reset(); setd(3, D_MINF, D_P0); run1(RR(0x3BF, 0x30, 3, 5)); check_d("dftsv inf?", 5, ~0ull, 0);
    reset(); setd(3, D_M0, D_P0); run1(RR(0x3BF, 0x04, 3, 5)); check_d("dftsv -0?", 5, ~0ull, 0);
    reset(); setd(3, D_DEN, D_MDEN); run1(RR(0x3BF, 0x02, 3, 5)); check_d("dftsv +denorm?", 5, ~0ull, 0);
    reset(); setd(3, D_DEN, D_MDEN); run1(RR(0x3BF, 0x01, 3, 5)); check_d("dftsv -denorm?", 5, 0, ~0ull);
    reset(); setd(3, D_1, D_M1); run1(RR(0x3BF, 0x7F, 3, 5)); check_d("dftsv normals are never special", 5, 0, 0);
    /* fesd: singles in words 0 and 2 -> doubles; frds: doubles -> singles in words 0 and 2 */
    reset(); setw(3, 0x3FC00000u, 0x12345678u, 0xC0000000u, 0x9ABCDEF0u);
    run1(RR(0x3B8, 0, 3, 5)); check_d("fesd 1.5f, -2.0f", 5, D_1_5, D_M2);
    reset(); setw(3, 0x7F800000u, 0, 0x80000001u, 0);
    run1(RR(0x3B8, 0, 3, 5)); check_d("fesd inf stays inf, -denormal -> +0", 5, D_INF, D_P0);
    reset(); setd(3, D_1_5, 0x3FF0000018000000ull);   /* 1 + 0.75 ulp(float) rounds UP (nearest) */
    run1(RR(0x3B9, 0, 3, 5)); check_w("frds 1.5, 1+0.75ulp (round to nearest)", 5, 0x3FC00000u, 0, 0x3F800001u, 0);
    reset(); setd(3, D_SNAN, D_BIG);
    run1(RR(0x3B9, 0, 3, 5)); check_w("frds NaN -> 0x7FC00000, 1e308 -> inf", 5, 0x7FC00000u, 0, 0x7F800000u, 0);
}

static void test_convert(void) {
    /* cflts: float * 2^(173-I8), toward zero, saturating */
    reset(); setw(3, 0x40700000u /* 3.75 */, 0xC0700000u /* -3.75 */, 0x4F32D05Eu /* 3e9 */, 0xCF32D05Eu);
    run1(RI8(0x1D8, 173, 3, 5)); check_w("cflts scale 0", 5, 3, (uint32_t)-3, 0x7FFFFFFFu, 0x80000000u);
    reset(); setw(3, 0x3FC00000u /* 1.5 */, 0xBFC00000u, 0, 0x80000000u /* -0 */);
    run1(RI8(0x1D8, 173 - 4, 3, 5)); check_w("cflts scale 4", 5, 24, (uint32_t)-24, 0, 0);
    reset(); setw(3, 0xBF800000u /* -1 */, 0x4F6E6B28u /* 4e9 */, 0x4FA2FAF0u /* ~5.47e9 */, 0x3F7FFFFFu);
    run1(RI8(0x1D9, 173, 3, 5)); check_w("cfltu scale 0", 5, 0, 0xEE6B2800u, 0xFFFFFFFFu, 0);
    /* csflt / cuflt: int / 2^(155-I8), truncated */
    reset(); setw(3, (uint32_t)-7, 0x7FFFFFFFu, 0, 0x80000000u);
    run1(RI8(0x1DA, 155, 3, 5)); check_w("csflt scale 0 (0x7FFFFFFF truncates)", 5, 0xC0E00000u, 0x4EFFFFFFu, 0, 0xCF000000u);
    reset(); setw(3, 3, 1, (uint32_t)-1, 0);
    run1(RI8(0x1DA, 155 - 1, 3, 5)); check_w("csflt scale 1", 5, 0x3FC00000u, 0x3F000000u, 0xBF000000u, 0);
    reset(); setw(3, 0xFFFFFFFFu, 1, 0x80000000u, 0);
    run1(RI8(0x1DB, 155, 3, 5)); check_w("cuflt scale 0", 5, 0x4F7FFFFFu, 0x3F800000u, 0x4F000000u, 0);
}

static void test_single(void) {
    /* extended range, round toward zero */
    reset(); setw(3, 0x3F800000u, 0x7FFFFFFFu, 0x3F800001u, 0x00000001u);
    setw(4, 0x33800000u /* 2^-24 */, 0x7FFFFFFFu, 0xBF800000u, 0x00000001u);
    run1(RR(0x2C4, 4, 3, 5));
    check_w("fa: 1+2^-24 truncates, Smax+Smax saturates, (1+u)-1, denormals are 0", 5, 0x3F800000u, 0x7FFFFFFFu, 0x34000000u, 0);
    reset(); setw(3, 0x40400000u, 0x00800000u, 0x7F800000u, 0); setw(4, 0x40000000u, 0x00800000u, 0x40000000u, 0);
    setw(6, 0x3F800000u, 0, 0, 0);
    run1(RRR(0xE, 5, 4, 3, 6));   /* fma rt=5 <- r3*r4 + r6 */
    check_w("fma 3*2+1, tiny*tiny -> 0, 2^128*2 -> Smax", 5, 0x40E00000u, 0, 0x7FFFFFFFu, 0);
}

static void test_integer_accumulate(void) {
    reset(); setw(3, 0x00030000u, 0xFFFF0000u, 0x7FFF0000u, 0x80000000u); setw(4, 0x00050000u, 0x00020000u, 0x7FFF0000u, 0x80000000u);
    setw(5, 10, 10, 1, 0);
    run1(RR(0x346, 4, 3, 5)); check_w("mpyhha (rt accumulates)", 5, 25, 8, 0x3FFF0002u, 0x40000000u);
    reset(); setw(3, 0xFFFF0000u, 0, 0, 0); setw(4, 0xFFFF0000u, 0, 0, 0); setw(5, 1, 7, 7, 7);
    run1(RR(0x34E, 4, 3, 5)); check_w("mpyhhau", 5, 0xFFFE0002u, 7, 7, 7);
    reset(); setw(3, 0xFFFFFFFFu, 1, 5, 0); setw(4, 0, 1, 5, 0); setw(5, 1, 0, 1, 0);
    run1(RR(0x340, 4, 3, 5)); check_w("addx (carry in = rt bit 0)", 5, 0, 2, 11, 0);
    reset(); setw(3, 1, 5, 0, 0); setw(4, 5, 5, 0, 0); setw(5, 1, 0, 0, 1);
    run1(RR(0x341, 4, 3, 5)); check_w("sfx rb-ra-(1-borrow bit)", 5, 4, 0xFFFFFFFFu, 0xFFFFFFFFu, 0);
    reset(); setw(3, 0xFFFFFFFFu, 0xFFFFFFFFu, 0, 0); setw(4, 0, 1, 0, 0); setw(5, 1, 0, 1, 0);
    run1(RR(0x342, 4, 3, 5)); check_w("cgx", 5, 1, 1, 0, 0);
    reset(); setw(3, 1, 5, 0, 6); setw(4, 1, 5, 0, 5); setw(5, 0, 1, 1, 1);
    run1(RR(0x343, 4, 3, 5)); check_w("bgx", 5, 0, 1, 1, 0);
    reset(); setw(3, 0x00000001u, 0x00000020u, 0x00000300u, 0x00004000u);
    run1(RR(0x1F0, 0, 3, 5)); check_w("orx", 5, 0x00004321u, 0, 0, 0);
}

static void test_shufb(void) {
    reset();
    for (int i = 0; i < 16; i++) { g_ctx.gpr[3]._u8[SPU_W(i)] = (uint8_t)i; g_ctx.gpr[4]._u8[SPU_W(i)] = (uint8_t)(0x10 + i); }
    static const uint8_t ctl[16] = { 0x00, 0x1F, 0x80, 0xC0, 0xE0, 0x13, 0x2F, 0x7F, 0x9A, 0xDF, 0xFF, 0x05, 0x10, 0x4A, 0x6B, 0xA0 };
    for (int i = 0; i < 16; i++) g_ctx.gpr[6]._u8[SPU_W(i)] = ctl[i];
    run1(RRR(0xB, 5, 4, 3, 6));
    /* 10xxxxxx -> 0x00, 110xxxxx -> 0xFF, 111xxxxx -> 0x80, else byte (c & 0x1F) of ra:rb */
    static const uint8_t want[16] = { 0x00, 0x1F, 0x00, 0xFF, 0x80, 0x13, 0x0F, 0x1F, 0x00, 0xFF, 0x80, 0x05, 0x10, 0x0A, 0x0B, 0x00 };
    int ok = 1; for (int i = 0; i < 16; i++) ok &= g_ctx.gpr[5]._u8[SPU_W(i)] == want[i];
    check("shufb control bytes", ok);
}

static void test_control(void) {
    /* no-ops: hints, nops, syncs, fscrwr, mtspr leave every register alone */
    const struct { const char* n; uint32_t w; } nops[] = {
        { "lnop", 0x00200000u }, { "nop", RR(0x201, 0, 0, 7) }, { "sync", 0x00400000u },
        { "sync.c", 0x00500000u }, { "dsync", 0x00600000u }, { "hbr", RR(0x1AC, 0, 9, 3) },
        { "hbra", RI18(0x08, 0x12345, 3) }, { "hbrr", RI18(0x09, 0x00010, 3) },
        { "fscrwr", RR(0x3BA, 0, 9, 0) }, { "mtspr", RR(0x10C, 0, 9, 3) },
    };
    for (unsigned k = 0; k < sizeof nops / sizeof nops[0]; k++) {
        reset(); u128 before[128]; memcpy(before, g_ctx.gpr, sizeof before);
        run1(nops[k].w);
        char b[64]; snprintf(b, sizeof b, "%s leaves the registers alone", nops[k].n);
        check(b, !memcmp(before, g_ctx.gpr, sizeof before));
        check_fell_through(nops[k].n);
    }
    /* FPSCR and the SPRs are not modelled: they read as zero (as in the lifted helpers) */
    reset(); run1(RR(0x398, 0, 0, 5)); check_w("fscrrd reads 0", 5, 0, 0, 0, 0);
    reset(); run1(RR(0x00C, 0, 3, 5)); check_w("mfspr reads 0", 5, 0, 0, 0, 0);
    /* stop / stopd */
    reset(); put32(0x100, 0x00001234u); { uint32_t c = spu_interp_run(&g_ctx, 0x100);
        check("stop 0x1234: code, status, pc", c == 0x1234 && g_ctx.stop_code == 0x1234 &&
              g_ctx.status == SPU_STATUS_STOPPED_BY_STOP && g_ctx.pc == 0x104); }
    reset(); put32(0x100, RR(0x140, 3, 4, 5)); { uint32_t c = spu_interp_run(&g_ctx, 0x100);
        check("stopd: code 0x3FFF", c == 0x3FFF && g_ctx.status == SPU_STATUS_STOPPED_BY_STOP && g_ctx.pc == 0x104); }
    /* a word no SPU runs halts the interpreter where it is */
    reset(); put32(0x100, 0x01000000u); spu_interp_run(&g_ctx, 0x100);
    check("unassigned opcode halts at its pc", g_ctx.status == SPU_STATUS_STOPPED_BY_HALT && g_ctx.pc == 0x100);
    /* halts */
    reset(); setw(3, 5, 0, 0, 0); setw(4, 5, 1, 1, 1); run1(RR(0x3D8, 4, 3, 0));
    check("heq 5==5 halts", g_ctx.status == SPU_STATUS_STOPPED_BY_HALT && g_ctx.pc == 0x100);
    reset(); setw(3, 5, 0, 0, 0); run1(RI10(0x4F, 5, 3, 0)); check_fell_through("hgti 5>5 does not halt");
    reset(); setw(3, 0xFFFFFFFFu, 0, 0, 0); run1(RI10(0x5F, 5, 3, 0));
    check("hlgti 0xFFFFFFFF>5 halts", g_ctx.status == SPU_STATUS_STOPPED_BY_HALT);
}

static void test_channels(void) {
    reset(); g_ch_val._u32[0] = 0xCAFEF00Du; g_ch_val._u32[1] = 0x11111111u;
    run1(RR(0x00D, 0, 29, 5));
    check("rdch $ch29", g_ch_last == 29 && g_ch_n == 1); check_w("rdch value", 5, 0xCAFEF00Du, 0x11111111u, 0, 0);
    reset(); setw(6, 0xABCD0001u, 2, 3, 4); run1(RR(0x10D, 0, 28, 6));
    check("wrch $ch28 gets rt", g_ch_last == 28 && g_ch_n == 1 && g_ch_val._u32[0] == 0xABCD0001u && g_ch_val._u32[3] == 4);
    reset(); g_ch_cnt = 3; run1(RR(0x00F, 0, 29, 5));
    check("rchcnt $ch29", g_ch_last == 29); check_w("rchcnt: count in the preferred word only", 5, 3, 0, 0, 0);
}

static void test_branches(void) {
    /* iret: to SRR0; the E bit (0x40000) enables interrupts */
    reset(); g_ctx.srr0 = 0x2000; put32(0x2000, 0x00000077u);
    put32(0x100, RR(0x1AA, 0, 0, 0) | 0x40000u);
    check("iret -> srr0", spu_interp_run(&g_ctx, 0x100) == 0x77 && g_ctx.pc == 0x2004 && g_ctx.int_enable == 1);
    /* bisled: link always written; branch only with an enabled event pending */
    reset(); setw(3, 0x3000, 0, 0, 0); put32(0x3000, 0x00000033u);
    g_ctx.event_status = 0x10; g_ctx.event_mask = 0x10;
    put32(0x100, RR(0x1AB, 0, 3, 7));
    check("bisled taken", spu_interp_run(&g_ctx, 0x100) == 0x33); check_w("bisled link", 7, 0x104, 0, 0, 0);
    reset(); setw(3, 0x3000, 0, 0, 0); put32(0x3000, 0x00000033u);
    g_ctx.event_status = 0x10; g_ctx.event_mask = 0x20;
    run1(RR(0x1AB, 0, 3, 7)); check_fell_through("bisled not taken (event masked)"); check_w("bisled link (not taken)", 7, 0x104, 0, 0, 0);
    /* bisl with rt == ra: the target is read before the link is written; D bit clears int_enable */
    reset(); setw(3, 0x3000, 0, 0, 0); put32(0x3000, 0x00000044u); g_ctx.int_enable = 1;
    put32(0x100, RR(0x1A9, 0, 3, 3) | 0x80000u);
    check("bisl rt==ra", spu_interp_run(&g_ctx, 0x100) == 0x44 && g_ctx.int_enable == 0);
    check_w("bisl link", 3, 0x104, 0, 0, 0);
    /* conditional indirect: the condition is rt's preferred word / halfword */
    struct { const char* n; uint32_t op; uint32_t cond; int taken; } ci[] = {
        { "biz 0", 0x128, 0, 1 }, { "biz 1", 0x128, 1, 0 },
        { "binz 0x80000000", 0x129, 0x80000000u, 1 }, { "binz 0", 0x129, 0, 0 },
        { "bihz 0x00010000 (halfword 0)", 0x12A, 0x00010000u, 1 }, { "bihz 0x00000001", 0x12A, 1, 0 },
        { "bihnz 0x00010000 (halfword 0)", 0x12B, 0x00010000u, 0 }, { "bihnz 0x00008000", 0x12B, 0x8000u, 1 },
    };
    for (unsigned k = 0; k < sizeof ci / sizeof ci[0]; k++) {
        reset(); setw(3, 0x3000 | 0x3, 0, 0, 0); setw(8, ci[k].cond, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
        put32(0x3000, 0x00000055u);
        if (ci[k].taken) { put32(0x100, RR(ci[k].op, 0, 3, 8)); check(ci[k].n, spu_interp_run(&g_ctx, 0x100) == 0x55 && g_ctx.pc == 0x3004); }
        else { run1(RR(ci[k].op, 0, 3, 8)); check_fell_through(ci[k].n); }
    }
    /* relative / absolute direct branches and links */
    reset(); put32(0x100, RI16(0x066, 0x40, 9)); put32(0x200, 0x00000066u);
    check("brsl +0x100", spu_interp_run(&g_ctx, 0x100) == 0x66); check_w("brsl link (preferred word only)", 9, 0x104, 0, 0, 0);
    reset(); put32(0x100, RI16(0x062, 0x1000 >> 2, 9)); put32(0x1000, 0x00000067u);
    check("brasl 0x1000", spu_interp_run(&g_ctx, 0x100) == 0x67); check_w("brasl link", 9, 0x104, 0, 0, 0);
    reset(); setw(8, 0x00010000u, 0, 0, 0); put32(0x100, RI16(0x044, 4, 8)); put32(0x110, 0x00000068u);
    check("brhz on halfword 0", spu_interp_run(&g_ctx, 0x100) == 0x68);
    reset(); put32(0x40000 - 4, RI16(0x064, 2, 0)); put32(0x4, 0x00000069u);
    check("br wraps at the end of LS", spu_interp_run(&g_ctx, 0x3FFFC) == 0x69);
}

static void test_ri7(void) {
    /* i7 is signed for the shifts/rotates, unsigned for the generate-controls */
    reset(); setw(3, 0x00010203u, 0x04050607u, 0x08090A0Bu, 0x0C0D0E0Fu);
    run1(RI7(0x1FD, -4, 3, 5)); check_w("rotqmbyi -4: 4 bytes right", 5, 0, 0x00010203u, 0x04050607u, 0x08090A0Bu);
    reset(); setw(3, 0x80000000u, 0x00000001u, 0xFFFFFFFFu, 0x00000040u);
    run1(RI7(0x07A, -31, 3, 5)); check_w("rotmai -31", 5, 0xFFFFFFFFu, 0, 0xFFFFFFFFu, 0);
    reset(); setw(3, 0x1000, 0, 0, 0);
    run1(RI7(0x1F6, 0x74, 3, 5));   /* cwd 0x74(r3): (0x1074 & 0xC) = 4 -> word 1 */
    check_w("cwd", 5, 0x10111213u, 0x00010203u, 0x18191A1Bu, 0x1C1D1E1Fu);
}

static void test_loads(void) {
    reset();
    for (int i = 0; i < 16; i++) g_ctx.ls[0x1230 + i] = (uint8_t)(0xA0 + i);
    setw(3, 0x1200, 0, 0, 0);
    run1(RI10(0x34, 0x3, 3, 5));   /* lqd r5, 0x30(r3): I10 scaled by 16 */
    check_w("lqd", 5, 0xA0A1A2A3u, 0xA4A5A6A7u, 0xA8A9AAABu, 0xACADAEAFu);
    reset(); for (int i = 0; i < 16; i++) g_ctx.ls[0x1230 + i] = (uint8_t)i;
    run1(RI16(0x061, 0x1230 >> 2 | 1, 5));   /* lqa: low 4 bits of the address ignored */
    check_w("lqa", 5, 0x00010203u, 0x04050607u, 0x08090A0Bu, 0x0C0D0E0Fu);
    reset(); setw(5, 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u); setw(3, 0x3FFF0, 0, 0, 0); setw(4, 0x20, 0, 0, 0);
    run1(RR(0x144, 4, 3, 5));          /* stqx: (0x3FFF0 + 0x20) wraps to 0x10 */
    check("stqx wraps", g_ctx.ls[0x10] == 0x11 && g_ctx.ls[0x1F] == 0x00 && g_ctx.ls[0x13] == 0x44);
}

/* ======================================================================================== */
/* 2. interpreter vs lifted                                                                  */
/* ======================================================================================== */
#ifdef LIFTED_CASES_INC
static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t)(g_rng >> 16); }
static uint32_t word_any(void) {
    static const uint32_t sp[] = { 0, ~0u, 0x80000000u, 0x7FFFFFFFu, 1, 0xFFFFu, 0x10000u, 0x8000u, 0xFFFF0000u,
        0x7Fu, 0x80u, 0xFFu, 0x01010101u, 0x80808080u, 0x7F7F7F7Fu, 0x00FF00FFu,
        /* singles */ 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FFFFFFFu, 0x00800000u,
        0x00000001u, 0x80000001u, 0x4F000000u, 0x4EFFFFFFu, 0x4F800000u, 0x33800000u,
        /* double high words */ 0x7FF00000u, 0x7FF80000u, 0x3FF00000u, 0xBFF00000u, 0x000FFFFFu, 0x80000000u, 0x7FEFFFFFu };
    switch (rnd() & 7) {
    case 0: case 1: return sp[rnd() % (sizeof sp / sizeof sp[0])];
    case 2: return rnd() % 70;
    case 3: return (uint32_t)(0 - (rnd() % 70));
    case 4: return ((1 + rnd() % 254) << 23) | (rnd() & 0x7FFFFF) | (rnd() & 1) << 31;   /* normal single */
    case 5: return rnd() & 0x3FFF0;                                                        /* LS address */
    default: return rnd();
    }
}
static void fill_reg(spu_context* c, int r) {
    for (int i = 0; i < 4; i++) c->gpr[r]._u32[i] = word_any();
    if ((rnd() & 3) == 0) { /* a double in each lane: shared high/low words */
        for (int d = 0; d < 2; d++) c->gpr[r]._u32[2 * d + 1] = (rnd() & 1) ? 0 : rnd();
    }
}
static spu_context g_lc;    /* the lifted side */
static uint8_t g_ls0[SPU_LS_SIZE];

/* Run the lifted case; returns the state the interpreter's would be in (next pc etc). */
static void run_lifted(long idx, uint32_t pc) {
    g_spu_trampoline_fn = 0; g_lc_called = 0; g_lc.pc = pc; g_lc.status = SPU_STATUS_RUNNING;
    g_lc_cases[idx].fn(&g_lc);
    if (g_lc_called) g_lc.pc = g_lc_target;
    else if (g_lc.status & SPU_STATUS_STOPPED_BY_STOP) g_lc.pc = (pc + 4) & 0x3FFFC;
    else if (g_lc.status & SPU_STATUS_STOPPED_BY_HALT) g_lc.pc = pc;
    else if (!g_spu_trampoline_fn) g_lc.pc = (pc + 4) & 0x3FFFC;
    g_lc.pc &= 0x3FFFC;
}
static int run_lifted_cases(long trials) {
    long bad = 0, n = 0, decode_bad = 0;
    for (int i = 0; i < SPU_LS_SIZE; i++) g_ls0[i] = (uint8_t)rnd();
    for (long ci = 0; ci < LC_NCASES; ci++) {
        const uint32_t insn = g_lc_cases[ci].insn, pc = g_lc_cases[ci].pc;
        spu_ins d; spu_decode1(insn, pc, &d);
        if (strcmp(spu_op_name[d.op], g_lc_cases[ci].name)) {
            if (decode_bad++ < 10) printf("DECODE %08X: interpreter '%s', ISA '%s'\n", insn, spu_op_name[d.op], g_lc_cases[ci].name);
            continue;
        }
        const int is_store = !strncmp(g_lc_cases[ci].name, "stq", 3);
        int shown = 0;
        for (long t = 0; t < trials; t++) {
            for (int r = 0; r < 128; r++) if (t == 0 || (rnd() & 1)) fill_reg(&g_ctx, r);
            g_ctx.srr0 = rnd() & 0x3FFFC; g_ctx.int_enable = rnd() & 1;
            g_ctx.event_status = (rnd() & 1) ? 0x10 : 0; g_ctx.event_mask = (rnd() & 1) ? 0x10 : 0;
            g_ctx.irq_saved = 0; g_ctx.image_id = -1; g_ctx.stop_code = 0; g_ctx.status = SPU_STATUS_RUNNING;
            memcpy(g_lc.gpr, g_ctx.gpr, sizeof g_ctx.gpr);
            g_lc.srr0 = g_ctx.srr0; g_lc.int_enable = g_ctx.int_enable; g_lc.event_status = g_ctx.event_status;
            g_lc.event_mask = g_ctx.event_mask; g_lc.irq_saved = 0; g_lc.image_id = -1; g_lc.stop_code = 0;
            /* the code word is in LS on both sides (lqr may read its own quadword) */
            put32(pc, insn); memcpy(g_lc.ls + (pc & ~15u), g_ctx.ls + (pc & ~15u), 16);
            u128 chv = { ._u32 = { rnd(), rnd(), rnd(), rnd() } }; const uint32_t chc = rnd() & 0xFF;

            g_ch_n = 0; g_ch_last = ~0u; g_ch_val = chv; g_ch_cnt = chc;
            g_ctx.pc = pc; const int stopped = spu_step(&g_ctx);
            if (!stopped) g_ctx.pc &= 0x3FFFC;
            const uint32_t i_ch_n = g_ch_n, i_ch_last = g_ch_last; const u128 i_ch_val = g_ch_val;

            g_ch_n = 0; g_ch_last = ~0u; g_ch_val = chv; g_ch_cnt = chc;
            run_lifted(ci, pc);

            const int stop_mask = SPU_STATUS_STOPPED_BY_STOP | SPU_STATUS_STOPPED_BY_HALT;
            int ok = !memcmp(g_ctx.gpr, g_lc.gpr, sizeof g_ctx.gpr)
                  && g_ctx.pc == g_lc.pc
                  && (g_ctx.status & stop_mask) == (g_lc.status & stop_mask)
                  && (!(g_ctx.status & SPU_STATUS_STOPPED_BY_STOP) || g_ctx.stop_code == g_lc.stop_code)
                  && g_ctx.int_enable == g_lc.int_enable
                  && i_ch_n == g_ch_n && i_ch_last == g_ch_last && !memcmp(&i_ch_val, &g_ch_val, 16);
            if (is_store || ok) ok = ok && !memcmp(g_ctx.ls, g_lc.ls, SPU_LS_SIZE);
            n++;
            if (!ok) {
                bad++;
                if (shown++ < 2) {
                    printf("MISMATCH %-9s %08X @%05X: interp pc=%05X st=%X code=%X ie=%u | lifted pc=%05X st=%X code=%X ie=%u\n",
                           g_lc_cases[ci].name, insn, pc, g_ctx.pc, g_ctx.status, g_ctx.stop_code, g_ctx.int_enable,
                           g_lc.pc, g_lc.status, g_lc.stop_code, g_lc.int_enable);
                    for (int r = 0; r < 128; r++)
                        if (memcmp(&g_ctx.gpr[r], &g_lc.gpr[r], 16))
                            printf("   r%-3d interp %08X %08X %08X %08X  lifted %08X %08X %08X %08X\n", r,
                                   g_ctx.gpr[r]._u32[0], g_ctx.gpr[r]._u32[1], g_ctx.gpr[r]._u32[2], g_ctx.gpr[r]._u32[3],
                                   g_lc.gpr[r]._u32[0], g_lc.gpr[r]._u32[1], g_lc.gpr[r]._u32[2], g_lc.gpr[r]._u32[3]);
                }
            }
            if (is_store || !ok) { memcpy(g_ctx.ls, g_ls0, SPU_LS_SIZE); memcpy(g_lc.ls, g_ls0, SPU_LS_SIZE); }
            else { memcpy(g_ctx.ls + (pc & ~15u), g_ls0 + (pc & ~15u), 16); memcpy(g_lc.ls + (pc & ~15u), g_ls0 + (pc & ~15u), 16); }
        }
    }
    printf("interpreter vs lifted: %ld cases, %ld trials, %ld mismatches, %ld decode mismatches\n",
           (long)LC_NCASES, n, bad, decode_bad);
    return bad || decode_bad;
}
#endif

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    spu_context_init(&g_ctx, 0);
    test_double();
    test_convert();
    test_single();
    test_integer_accumulate();
    test_shufb();
    test_control();
    test_channels();
    test_branches();
    test_ri7();
    test_loads();
    printf("hand-computed vectors: %ld checks, %ld failures\n", g_checks, g_fail);
    int rc = g_fail != 0;
#ifdef LIFTED_CASES_INC
    {
        long trials = argc > 1 ? atol(argv[1]) : 6;
        spu_context_init(&g_ctx, 0); spu_context_init(&g_lc, 0);
        if (!freopen(
#ifdef _WIN32
                "NUL",
#else
                "/dev/null",
#endif
                "w", stderr)) return 2;   /* the lifter's halt-assert traces */
        rc |= run_lifted_cases(trials);
    }
#endif
    printf("test_spu_interp_isa: %s\n", rc ? "FAIL" : "PASS");
    return rc;
}
