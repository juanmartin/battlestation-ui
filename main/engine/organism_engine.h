#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ORGANISM_BUFFER_COUNT 3u
#define ORGANISM_AUDIO_BANDS 16
#define ORGANISM_SPECTRUM_BINS 128
#define ORGANISM_WAVE_SAMPLES 256

typedef enum {
    ORGANISM_VISUAL_DRIFT = 0,
    ORGANISM_VISUAL_INK,
    ORGANISM_VISUAL_RIPPLE,
    ORGANISM_VISUAL_AURORA,
    ORGANISM_VISUAL_BLOOM,
    ORGANISM_VISUAL_SPECTRA,
    ORGANISM_VISUAL_OSCILLOGRAM,
    ORGANISM_VISUAL_SPECTROGRAM,
    ORGANISM_VISUAL_SPECTROGRAM_3D,
    ORGANISM_VISUAL_VECTORSCOPE,
    ORGANISM_VISUAL_CYMATICS,
    ORGANISM_VISUAL_COUNT
} organism_visual_t;

typedef void *(*organism_alloc_fn)(size_t size);
typedef void (*organism_free_fn)(void *ptr);

/*
 * Optional second core. A renderer splits a frame into independent jobs
 * (disjoint rows of dst; shared state read-only) and hands them to run(),
 * which calls job(ctx, index, worker) once for every index in [0, count),
 * possibly on two cores at once, and returns when all calls have finished.
 * worker (0 or 1) selects per-worker scratch. The output does not depend
 * on how jobs are distributed. A zeroed organism_parallel_t runs them in
 * order on the calling task.
 */
#define ORGANISM_MAX_WORKERS 2
typedef void (*organism_job_fn)(void *ctx, int index, int worker);
typedef struct {
    void (*run)(void *user, organism_job_fn job, void *ctx, int count);
    void *user;
} organism_parallel_t;

static inline void organism_parallel_for(const organism_parallel_t *parallel,
                                         organism_job_fn job, void *ctx,
                                         int count)
{
    if (parallel != NULL && parallel->run != NULL && count > 1) {
        parallel->run(parallel->user, job, ctx, count);
        return;
    }
    for (int i = 0; i < count; i++) {
        job(ctx, i, 0);
    }
}

typedef struct {
    int width;
    int height;
    int particle_count;                 /* <= 4096, > 0 */
    uint16_t *buffers[ORGANISM_BUFFER_COUNT]; /* caller-owned RGB565 */
    organism_alloc_fn alloc;
    organism_free_fn free;
    uint32_t seed;
    bool rotate_180; /* render the panel's physical orientation (180°) */
    organism_parallel_t parallel; /* optional; zeroed = single task */
} organism_engine_config_t;

typedef struct {
    float bass;    /* 0..1 */
    float mid;     /* 0..1 */
    float treble;  /* 0..1 */
    float level;   /* 0..1 */
    uint8_t bands[ORGANISM_AUDIO_BANDS]; /* normalized 0..255 */
    uint8_t spectrum[ORGANISM_SPECTRUM_BINS]; /* grouped FFT bins, 0..255 */
    int16_t wave_l[ORGANISM_WAVE_SAMPLES];
    int16_t wave_r[ORGANISM_WAVE_SAMPLES];
    uint16_t wave_count; /* oldest-first valid samples in the array prefix */
    float dominant_hz;   /* strongest interpolated FFT bin; 0 when invalid */
} organism_audio_t;

typedef struct {
    int gain;   /* 25..400 percent */
    int speed;  /* 10..200 percent */
    int trail;  /* 0..95 percent persistence */
} organism_params_t;

typedef struct {
    int16_t x;
    int16_t y;
    bool active;
} organism_touch_t;

typedef struct organism_engine organism_engine_t;

/*
 * Each cfg->buffers[i] must hold width * height RGB565 pixels. The engine
 * clears the three buffers on create and owns no framebuffers. All engine
 * state is allocated through cfg->alloc and released through cfg->free.
 *
 * The engine is not internally synchronized: create, step, destroy and the
 * setters are expected to run from one task (or under an external lock).
 */
organism_engine_t *organism_engine_create(const organism_engine_config_t *cfg);
void organism_engine_destroy(organism_engine_t *engine);

/* Clamped to 0..1; NaN/Inf is treated as 0. Copies the latest input. */
void organism_engine_set_audio(organism_engine_t *engine, const organism_audio_t *audio);

/* Selects one of six scenes and clears the old scene's trail history. */
void organism_engine_set_visual(organism_engine_t *engine,
                                organism_visual_t visual);
organism_visual_t organism_engine_get_visual(const organism_engine_t *engine);

/*
 * Time-based scenes run at the panel's 60 Hz: scroll and smoothing advance
 * by the real frame time, counted in half-ticks (1/60 s; the classic 30 fps
 * frame is 2). Other scenes step once per frame at 30 fps.
 */
bool organism_visual_time_based(organism_visual_t visual);

/* Half-ticks since the previous frame, clamped to 1..8; 2 (the default)
 * renders exactly the classic 30 fps frame. Pass 2 for scenes that are not
 * time-based. */
void organism_engine_set_half_ticks(organism_engine_t *engine, int half_ticks);

/* Live visual tuning; NULL restores the defaults (100/100/60). */
void organism_engine_set_params(organism_engine_t *engine,
                                const organism_params_t *params);

/* An active point attracts and swirls nearby particles; a strong bass beat
 * repels them. Each inactive -> active transition also starts a visible
 * ripple/burst at the touch point. */
void organism_engine_set_touch(organism_engine_t *engine, const organism_touch_t *touch);

/* Render one frame into the next buffer. Returns the new front index 0..2.
 * Requires cfg->buffers to be provided. */
int organism_engine_step(organism_engine_t *engine);

/* Render into a caller-provided physical buffer. src is the previous frame
 * (NULL clears to black). No engine-owned buffers are required.
 *
 * A renderer may rely on src holding exactly what the engine wrote into it
 * (CYMATIC reads one pixel per 4x4 block there), so any change the caller
 * makes to a frame after this returns must be reported with
 * organism_engine_mark_overlay() before the frame is passed back as src. */
void organism_engine_step_into(organism_engine_t *engine, uint16_t *dst,
                               const uint16_t *src);

/* The caller drew over logical rows y0..y1-1 of frame (for example the
 * control badges) after the engine rendered it. */
void organism_engine_mark_overlay(organism_engine_t *engine,
                                  const uint16_t *frame, int y0, int y1);
const uint16_t *organism_engine_buffer(const organism_engine_t *engine, int index);
