/* ps3_fast_cores_pick (ps3emu/cpu_place.h): which logical processors are the fast ones. On Windows it also runs the
 * calls themselves on this machine's CPU. tools/test_cpu_place.py builds and runs it. */
#include "ps3emu/cpu_place.h"
#include <stdio.h>

static int s_bad;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); s_bad++; } } while (0)

int main(void)
{
    uint32_t id[28] = { 0 }, out[28];
    uint8_t cls[28] = { 0 };

    CHECK(ps3_fast_cores_pick(id, cls, 0, 4, out) == 0);
    /* 8 performance cores of two threads, then 12 efficiency cores (an i7-14700HX); CPU set ids start at 256 */
    for (unsigned i = 0; i < 28; i++) { id[i] = 256 + i; cls[i] = i < 16; }
    CHECK(ps3_fast_cores_pick(id, cls, 28, 4, out) == 16);
    CHECK(out[0] == 256 && out[15] == 271);
    /* the fast ones last, with a third, slower class between */
    for (unsigned i = 0; i < 28; i++) cls[i] = i < 10 ? 0 : i < 20 ? 1 : 2;
    CHECK(ps3_fast_cores_pick(id, cls, 28, 4, out) == 8);
    CHECK(out[0] == 276 && out[7] == 283);
    /* one kind of core: nothing to prefer */
    for (unsigned i = 0; i < 28; i++) cls[i] = 1;
    CHECK(ps3_fast_cores_pick(id, cls, 28, 4, out) == 0);
    /* too few fast ones to put the threads on */
    for (unsigned i = 0; i < 28; i++) cls[i] = i < 2;
    CHECK(ps3_fast_cores_pick(id, cls, 28, 4, out) == 0);

    ps3_fast_core_thread("test");
    ps3_fast_cores_set(1);
#ifdef _WIN32
    CHECK(ps3_fast_cores_on() == 1);
#endif
    ps3_fast_cores_set(0);
    CHECK(ps3_fast_cores_on() == 0);
    ps3_fast_core_spu_thread("test spu");
    CHECK(ps3_spu_fast_cores_on() == 0);           /* off unless asked for, and apart from the other */
    ps3_spu_fast_cores_set(1);
#ifdef _WIN32
    CHECK(ps3_spu_fast_cores_on() == 1);
#endif
    CHECK(ps3_fast_cores_on() == 0);
    ps3_spu_fast_cores_set(0);
    CHECK(ps3_spu_fast_cores_on() == 0);
    printf("test_cpu_place: %s\n", s_bad ? "failed" : "ok");
    return s_bad != 0;
}
