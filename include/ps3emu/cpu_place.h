/*
 * The few threads every frame waits on in turn (the title's main thread, the RSX walk, the render thread), kept on a
 * hybrid CPU's fast cores.
 *
 * An Intel CPU since the 12th generation has performance and efficiency cores, and Windows moves threads between them by
 * what they look like. A main thread that polls for its SPU jobs with PAUSE looks idle to the CPU's hints, so Windows may
 * give it an efficiency core, where its real work then takes up to twice as long. The SPU workers are left to Windows:
 * there are more of them than fast cores to give, and they share their jobs out by themselves. system.spu_fast_cores
 * (PS3_SPU_FAST_CORES, off) prefers the fast cores for those of SPUs 0-3 as well, a switch of its own.
 *
 * CPU sets, not an affinity mask: a preference Windows can override, and one that leaves the process mask alone.
 * On a CPU with one kind of core, or a Windows without the calls, nothing is done. system.fast_cores
 * (PS3_FAST_CORES): on or off; off unless the port or the player says otherwise.
 */
#ifndef PS3EMU_CPU_PLACE_H
#define PS3EMU_CPU_PLACE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The calling thread is one of them, called name in the log. Once a thread. */
void ps3_fast_core_thread(const char* name);
/* Switch it while the game runs, and read it: 1 on, 0 off, whether or not the CPU has two kinds of core. */
void ps3_fast_cores_set(int on);
int  ps3_fast_cores_on(void);
/* The same for SPU workers, with system.spu_fast_cores. */
void ps3_fast_core_spu_thread(const char* name);
void ps3_spu_fast_cores_set(int on);
int  ps3_spu_fast_cores_on(void);

/* The choice alone, for the test: of n logical processors with these efficiency classes (higher is faster), the ids of
 * the fastest class into out. Returns how many; 0 when all are of one class, or fewer than min_fast are fast. */
unsigned ps3_fast_cores_pick(const uint32_t* id, const uint8_t* cls, unsigned n, unsigned min_fast, uint32_t* out);

#ifdef __cplusplus
}
#endif

#endif /* PS3EMU_CPU_PLACE_H */
