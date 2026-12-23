/* rsx_lit_share.h: a batch's later draws find an earlier draw's lit copy when, and only when, theirs would be the same;
 * the lit buffer's size by video memory. tools/test_rsx_lit_share.py builds and runs it. */
#include "rsx_lit_share.h"
#include <stdio.h>

static int s_bad;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); s_bad++; } } while (0)

static rsx_lit_share s;

int main(void)
{
    static const int blocks[2];
    rsx_lit_key k, d;
    uint32_t h = 7, l = 7;
    memset(&k, 0, sizeof k);
    k.block = &blocks[0]; k.io = 0x123400; k.seq = 5; k.res_vb = 640; k.res_gen = 2; k.nverts = 300;
    for (int i = 0; i < 16; i++) k.rel[i] = RSX_LIT_SHARE_NONE;
    k.rel[0] = 0; k.rel[2] = 12;

    rsx_lit_share_add(&s, &k, 1, 2);                  /* before the first batch: not kept */
    CHECK(!rsx_lit_share_find(&s, &k, &h, &l));
    CHECK(h == 7 && l == 7);
    rsx_lit_share_reset(&s);
    CHECK(!rsx_lit_share_find(&s, &k, &h, &l));
    rsx_lit_share_add(&s, &k, 1000, 2000);
    CHECK(rsx_lit_share_find(&s, &k, &h, &l) && h == 1000 && l == 2000);

    /* a difference in any one field is another copy, whatever slot it hashes to */
    for (int f = 0; f < 6 + 16; f++) {
        d = k;
        switch (f) {
        case 0: d.block = &blocks[1]; break;
        case 1: d.io += 128; break;
        case 2: d.seq++; break;
        case 3: d.res_vb++; break;
        case 4: d.res_gen++; break;
        case 5: d.nverts++; break;
        default: d.rel[f - 6] = 24;
        }
        CHECK(!rsx_lit_key_same(&k, &d));
        CHECK(!rsx_lit_share_find(&s, &d, &h, &l));
    }

    /* a clash takes the slot: the first key misses, it is never given the other's copy */
    d = k;
    d.seq = 6;                                        /* not in the hash */
    CHECK(rsx_lit_share_slot(&d) == rsx_lit_share_slot(&k));
    rsx_lit_share_add(&s, &d, 3000, 4000);
    CHECK(!rsx_lit_share_find(&s, &k, &h, &l));
    CHECK(rsx_lit_share_find(&s, &d, &h, &l) && h == 3000 && l == 4000);

    rsx_lit_share_reset(&s);                          /* the next batch has none of this one's */
    CHECK(!rsx_lit_share_find(&s, &d, &h, &l));

    /* the batch count wraps: an entry of batch 1 is not found in the batch 1 after it */
    memset(&s, 0, sizeof s);
    rsx_lit_share_reset(&s);
    rsx_lit_share_add(&s, &k, 1, 2);
    s.batch = 0xFFFFFFFFu;
    rsx_lit_share_reset(&s);
    CHECK(s.batch == 1);
    CHECK(!rsx_lit_share_find(&s, &k, &h, &l));

    CHECK(rsx_lit_half_mb(0) == 40);                  /* not known: as every card had */
    CHECK(rsx_lit_half_mb(2ull << 30) == 40);
    CHECK(rsx_lit_half_mb(3ull << 30) == 80);
    CHECK(rsx_lit_half_mb(7ull << 30) == 160);
    printf("test_rsx_lit_share: %s\n", s_bad ? "failed" : "ok");
    return s_bad != 0;
}
