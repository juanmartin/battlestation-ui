#pragma once

/*
 * Bench-only phase timing for the organism renderers. The firmware bench
 * build (`idf.py -D ORGANISM_BENCH=1`) defines ORGANISM_BENCH and supplies
 * organism_prof_now_us()/organism_prof_add(); everywhere else (normal
 * firmware, host tests) the macros compile to nothing.
 */

#define ORGANISM_PROF_TRAIL 0 /* full-frame clear, fade and trail blends */
#define ORGANISM_PROF_LINES 1 /* 3D SPEC line drawing (calling task's bands) */
#define ORGANISM_PROF_JOBS 2  /* count: 3D SPEC bands the calling task ran */
#define ORGANISM_PROF_PHASES 3

#ifdef ORGANISM_BENCH
#include <stdint.h>

int64_t organism_prof_now_us(void);
void organism_prof_add(int phase, int64_t elapsed_us);

#define ORGANISM_PROF_BEGIN(name) const int64_t name = organism_prof_now_us()
#define ORGANISM_PROF_END(name, phase) \
    organism_prof_add((phase), organism_prof_now_us() - (name))
#define ORGANISM_PROF_COUNT(phase, n) organism_prof_add((phase), (n))
#else
#define ORGANISM_PROF_BEGIN(name) ((void)0)
#define ORGANISM_PROF_END(name, phase) ((void)0)
#define ORGANISM_PROF_COUNT(phase, n) ((void)0)
#endif
