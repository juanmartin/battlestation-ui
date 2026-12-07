#pragma once

/*
 * Frame-rate bench, compiled only into the bench build:
 *   idf.py -B build-ci-bench -D ORGANISM_BENCH=1 ... build
 * Boots, waits for Home Assistant, then runs a PSRAM bandwidth probe, every
 * Organism scene (synthetic audio and touch), a mount/unmount loop, the tuner
 * waveform page (quiet and with the tone as signal), the tone generator page
 * while its slider is dragged, the idle launcher and a 12 s tuner soak,
 * logging `bench:` lines (fps, phase times, per-core CPU). Normal images
 * contain none of this.
 */
#ifdef ORGANISM_BENCH

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

typedef struct {
    uint32_t frames;
    uint32_t errors;
    uint32_t periods;
    uint64_t period_us; /* frame start to frame start */
    uint32_t period_max_us;
    uint64_t audio_us;  /* features, capture and engine inputs */
    uint64_t step_us;   /* engine render (includes trail) */
    uint32_t step_max_us;
    uint64_t trail_us;  /* full-frame clear/fade/trail inside the step */
    uint64_t lines_us;  /* 3D SPEC lines, calling task's bands only */
    uint32_t jobs;      /* 3D SPEC bands the calling task ran */
    uint32_t periods_missed; /* periods over 20 ms: a 60 Hz refresh missed */
    uint64_t controls_us;
    uint64_t flush_us;  /* dummy-draw flush incl. buffer wait */
    uint32_t flush_max_us;
} organism_bench_stats_t;

void bench_start(lv_display_t *disp);

/* Organism hooks (main/apps/organism.c). */
void organism_bench_select(int visual);
const char *organism_bench_scene_name(int visual);
void organism_bench_set_synthetic(bool audio, bool touch);
void organism_bench_set_parallel(bool enabled); /* core-0 helper on/off */
/* Frame period cap for the next frames; 0 restores ORGANISM_FRAME_MS. */
void organism_bench_set_frame_ms(uint32_t frame_ms);
void organism_bench_take_stats(organism_bench_stats_t *out);

/* Tuner hooks (main/apps/tuner.c); call with the display lock held. */
typedef enum {
    TUNER_BENCH_TAB_TUNER = 0,
    TUNER_BENCH_TAB_TONE,
    TUNER_BENCH_TONE_PLAY,
    TUNER_BENCH_TONE_FREQ,
    TUNER_BENCH_TONE_PREVIEW,
} tuner_bench_obj_t;

lv_obj_t *tuner_bench_obj(tuner_bench_obj_t which);

/* Tuner page experiments, applied by the tuner's own timer:
 * 0 normal, 1 no waveform updates, 2 waveform without round caps,
 * 3 waveform with half the points. */
void tuner_bench_set_variant(int variant);
/* The tone preview's current points (object-relative). */
const lv_point_precise_t *tuner_bench_preview(uint32_t *count);

#endif
