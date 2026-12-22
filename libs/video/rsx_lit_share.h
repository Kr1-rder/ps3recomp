/*
 * The lit copies a batch has made of kept blocks (rsx_kept.h), so that a second draw of one reads the first's.
 *
 * The vertex pass (rsx_d3d12_backend.c) makes a lit copy of a kept block's every vertex for each draw of it, in a
 * buffer of a fixed size a batch. A title draws a block more than once in a frame -- depth, shadows, colour, and an
 * object's sub-ranges -- and each draw took a copy of its own with the same bytes. God of War: Ascension's temple
 * roof (TEM775) filled the buffer that way every frame; every draw after that went back to the CPU's conversion, and the
 * game to 6-12 frames a second.
 *
 * A copy is shared only by a draw that would have made the same one: the same block at the same IO offset, laid out in
 * the resident part where it was, the same job's record (its sequence number), and the same arrays read at the same places
 * in a vertex. Draws with arrays outside the block keep a copy of their own. No D3D12 here, so a test can build it alone
 * (libs/video/tests/test_rsx_lit_share.c). Not locked: draws are recorded by one thread, and a batch
 * starts only when it has handed the last one over.
 */
#ifndef RSX_LIT_SHARE_H
#define RSX_LIT_SHARE_H

#include <stdint.h>
#include <string.h>

#define RSX_LIT_SHARE_N 4096u        /* direct mapped, a power of two: a clash costs a copy, nothing else */
#define RSX_LIT_SHARE_NONE 0xFFFFFFFFu

typedef struct rsx_lit_key {
    const void* block;
    uint32_t io, seq;                /* where it is drawn from, and its record */
    uint32_t res_vb, res_gen, nverts;
    uint32_t rel[16];                /* each attribute's offset in a vertex, RSX_LIT_SHARE_NONE for one not read */
} rsx_lit_key;

typedef struct rsx_lit_share {
    uint32_t batch;                  /* entries of an earlier batch do not count */
    struct { uint32_t batch, hdr, lhdr; rsx_lit_key key; } e[RSX_LIT_SHARE_N];
} rsx_lit_share;

static inline uint32_t rsx_lit_share_slot(const rsx_lit_key* k)
{
    /* one block can be drawn with several sets of arrays in a batch: they are in the hash too */
    uint32_t h = (k->io >> 7) * 0x9E3779B1u;
    for (int i = 0; i < 16; i++) h = (h ^ k->rel[i]) * 0x01000193u;
    return (h ^ (h >> 15)) & (RSX_LIT_SHARE_N - 1u);
}

static inline int rsx_lit_key_same(const rsx_lit_key* a, const rsx_lit_key* b)
{
    return a->block == b->block && a->io == b->io && a->seq == b->seq && a->res_vb == b->res_vb &&
           a->res_gen == b->res_gen && a->nverts == b->nverts && memcmp(a->rel, b->rel, sizeof a->rel) == 0;
}

/* A new batch: its copies start from none. */
static inline void rsx_lit_share_reset(rsx_lit_share* s)
{
    if (++s->batch == 0) {           /* wrapped: no old entry may match */
        memset(s->e, 0, sizeof s->e);
        s->batch = 1;
    }
}

/* The batch's copy a draw with this key can read: 1, and where its headers are. */
static inline int rsx_lit_share_find(const rsx_lit_share* s, const rsx_lit_key* k, uint32_t* hdr, uint32_t* lhdr)
{
    const uint32_t i = rsx_lit_share_slot(k);
    if (!s->batch || s->e[i].batch != s->batch || !rsx_lit_key_same(&s->e[i].key, k)) return 0;
    *hdr = s->e[i].hdr;
    *lhdr = s->e[i].lhdr;
    return 1;
}

static inline void rsx_lit_share_add(rsx_lit_share* s, const rsx_lit_key* k, uint32_t hdr, uint32_t lhdr)
{
    const uint32_t i = rsx_lit_share_slot(k);
    if (!s->batch) return;           /* before the first reset */
    s->e[i].batch = s->batch;
    s->e[i].hdr = hdr;
    s->e[i].lhdr = lhdr;
    s->e[i].key = *k;
}

/* MB for a batch's half of the lit copies, by the video memory the process may use (bytes; 0 not known). It was 40 for
 * every card; two halves are made. */
static inline uint32_t rsx_lit_half_mb(uint64_t budget)
{
    const uint64_t gb = 1ull << 30;
    return budget >= 5 * gb ? 160u : budget >= 3 * gb ? 80u : 40u;
}

#endif /* RSX_LIT_SHARE_H */
