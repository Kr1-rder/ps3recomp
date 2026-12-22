#!/usr/bin/env python3
"""Every NV4097_SET_VERTEX_DATA* encoding reaches rsx_state's constant vertex attributes (rsx_commands.c), and none of
them writes another attribute or a neighbouring method's state."""
import os
from pathlib import Path
import subprocess
import tempfile

SOURCE = r"""
#include "rsx_commands.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
uint32_t ppu_hle_inject_base;
void vm_write32(uint32_t a, uint32_t v) { (void)a; (void)v; }
void ps3_ms(const char* k) { (void)k; }
uint32_t gcm_io_offset_to_ea(uint32_t io) { (void)io; return 0; }
unsigned long long ps3_ms_now(void) { return 0; }
static rsx_state st;
static int bad;
static uint32_t fb(float f) { uint32_t w; memcpy(&w, &f, 4); return w; }
static void set(uint32_t m, uint32_t v)
{
    if (rsx_process_method(&st, m, v) != 0) { printf("FAIL: method 0x%04X not taken\n", m); bad++; }
}
static void is(const char* what, int a, float x, float y, float z, float w)
{
    const float* v = st.vertex_data4f[a];
    if (fabsf(v[0] - x) + fabsf(v[1] - y) + fabsf(v[2] - z) + fabsf(v[3] - w) > 1e-5f) {
        printf("FAIL: %s: attribute %d is %g %g %g %g\n", what, a, v[0], v[1], v[2], v[3]);
        bad++;
    }
}
int main(void)
{
    rsx_state_init(&st);
    is("reset", 3, 0, 0, 0, 1);
    set(0x1940 + 3 * 4, 0x80FF00FFu);                       is("4UB, x the low byte", 3, 1, 0, 1, 128 / 255.0f);
    set(0x1940 + 3 * 4, 0xFFFFFFFFu);                       is("4UB white", 3, 1, 1, 1, 1);
    is("the attributes beside it", 2, 0, 0, 0, 1);          is("the attributes beside it", 4, 0, 0, 0, 1);
    set(0x1880 + 5 * 8, fb(2)); set(0x1884 + 5 * 8, fb(3)); is("2F", 5, 2, 3, 0, 1);
    set(0x1500 + 6 * 16, fb(1)); set(0x1504 + 6 * 16, fb(2)); set(0x1508 + 6 * 16, fb(3)); is("3F", 6, 1, 2, 3, 1);
    set(0x1E40 + 7 * 4, fb(9));                             is("1F", 7, 9, 0, 0, 1);
    set(0x1900 + 8 * 4, 0xFFFE0005u);                       is("2S", 8, 5, -2, 0, 1);
    set(0x1980 + 15 * 8, 0x00020001u); set(0x1984 + 15 * 8, 0x0004FFFDu); is("4S", 15, 1, 2, -3, 4);
    set(0x0A80 + 9 * 8, 0x00007FFFu); set(0x0A84 + 9 * 8, 0x7FFF0000u);   is("SCALED4S", 9, 1, 0, 0, 1);
    for (int i = 0; i < 4; i++) set(0x1C00 + 3 * 16 + i * 4, fb(0.5f));
    is("4F after 4UB", 3, .5f, .5f, .5f, .5f);
    /* The neighbours of the ranges are still their own. */
    set(0x1A00, 0x1234u);
    if (st.textures[0].offset != 0x1234u) { printf("FAIL: texture offset\n"); bad++; }
    is("attribute 15 after a texture offset", 15, 1, 2, -3, 4);
    if (!bad) printf("constant vertex attributes: all passed\n");
    return bad != 0;
}
"""

root = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    print('SKIP: builds with a POSIX cc')
    raise SystemExit(0)
with tempfile.TemporaryDirectory(prefix='rsx-vtx-const-') as tmp:
    src, binary = Path(tmp) / 'test.c', Path(tmp) / 'test'
    src.write_text(SOURCE)
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu17', '-O1', '-Wall', '-Wextra', '-I' + str(root / 'include'),
                    '-I' + str(root / 'libs/video'), str(src), str(root / 'libs/video/rsx_commands.c'),
                    str(root / 'libs/video/tests/rsx_inline_stub.c'), '-lm', '-o', str(binary)], check=True)
    result = subprocess.run([str(binary)], timeout=60, capture_output=True, text=True)
    print(result.stdout.strip())
    if result.returncode:
        raise SystemExit('test_rsx_vertex_constants failed')
