/*
 * ps3recomp - self-contained tests for where a texture's texels come from
 *
 *   cc -I include -I libs/video -o /tmp/t libs/video/tests/test_texture_sources.c \
 *      libs/video/rsx_texture_layout.c && /tmp/t
 *
 * Two rules of the D3D12 backend, for every format byte:
 *  - a DXT texture never comes from a surface the RSX drew, whatever surface was
 *    once at its offset (God of War: Ascension's streamed textures move about in
 *    video memory; one read as a cleared depth surface is flat yellow);
 *  - every packed colour format is one the decode turns into RGBA8.
 */
#include "rsx_texture_layout.h"

#include <stdio.h>

static int g_fail = 0;
#define CHECK(cond, fmt)                                                        \
    do { if (!(cond)) { printf("FAIL %s:%d  format 0x%02X: %s\n", __FILE__,     \
                               __LINE__, (unsigned)(fmt), #cond); g_fail++; } } while (0)

int main(void)
{
    static const u32 flags[4] = { 0x00u, 0x20u, 0x40u, 0x60u };   /* LN, UN */
    for (u32 b = 0x81u; b <= 0x9Fu; b++) {
        for (int f = 0; f < 4; f++) {
            const u32 fmt = b | flags[f];
            rsx_tex_layout L;
            rsx_texture_layout(fmt, 64, 64, &L);
            /* Exactly the block-compressed formats are kept from the surfaces. */
            CHECK(rsx_texture_can_be_surface(fmt) == !L.compressed, fmt);
            if (!rsx_texture_is_packed_colour(fmt)) continue;
            CHECK(L.fmt == RSX_TEXFMT_R8G8B8A8, fmt);
            CHECK(L.dst_row_bytes == 64u * 4u, fmt);
            CHECK(!L.compressed, fmt);
        }
    }
    /* Read through surfaces today, and they must go on being. */
    CHECK(rsx_texture_can_be_surface(0xA5u), 0xA5u);   /* the scene's colour, linear */
    CHECK(rsx_texture_can_be_surface(0x9Au), 0x9Au);
    CHECK(rsx_texture_can_be_surface(0x9Fu), 0x9Fu);
    CHECK(rsx_texture_can_be_surface(0x90u), 0x90u);
    /* And the formats with a path of their own are not packed ones. */
    CHECK(!rsx_texture_is_packed_colour(0x85u), 0x85u);
    CHECK(!rsx_texture_is_packed_colour(0x86u), 0x86u);
    CHECK(!rsx_texture_is_packed_colour(0x92u), 0x92u);

    /* R5G6B5 pure red, big-endian, through the identity crossbar: red. */
    {
        const u8 px[2] = { 0xF8, 0x00 };
        u8 out[4] = { 0 }, map[4];
        rsx_tex_layout L;
        rsx_texture_layout(0xA4u, 1, 1, &L);
        rsx_texture_decode(out, 4, px, 1, 1, &L, 0);
        rsx_texture_component_remap(0xAAE4u, 0xA4u, map);   /* A, R, G, B */
        CHECK(out[map[1]] == 255 && out[map[2]] == 0 && out[map[3]] == 0 && out[map[0]] == 255, 0xA4u);
    }
    /* The capture's summary of compressed blocks. */
    {
        u8 b[48] = { 0 };
        u32 m[3], flat, zero;
        b[8] = 0x00; b[9] = 0xF8; b[10] = 0x00; b[11] = 0xF8;     /* BC3: red to red */
        b[24] = 0xFF; b[25] = 0xFF; b[26] = 0x00; b[27] = 0x00;   /* white to black */
        CHECK(rsx_texture_bc_summary(b, sizeof b, 16, m, &flat, &zero) == 3, 0x88u);
        CHECK(m[0] == (255u + 127u) / 3u && m[1] == 42u && m[2] == 42u, 0x88u);
        CHECK(flat == 66 && zero == 33, 0x88u);   /* the red one and the empty one; the empty one */
        CHECK(rsx_texture_bc_summary(b, 4, 8, m, &flat, &zero) == 0, 0x86u);
        CHECK(rsx_texture_bc_summary(b, sizeof b, 0, m, &flat, &zero) == 0, 0x85u);
    }
    if (g_fail) { printf("%d failed\n", g_fail); return 1; }
    printf("texture sources: all passed\n");
    return 0;
}
