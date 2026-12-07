/*
 * Golden frames for the organism renderers.
 *
 * Renders every scene for a fixed number of frames with deterministic audio
 * and touch input at the fixed (nominal 33.3 ms) frame time and compares a
 * hash of each output frame with the values recorded in organism_golden.h.
 * Two configurations also draw a controls overlay into every output after
 * the step, as the app does, so the next frame's trail source holds pixels
 * the engine did not write. Renderer optimisations must keep every frame
 * bit-exact.
 *
 * Regenerate (only when a visual change is intended):
 *   build-host-ci/test_organism_golden --generate > tests/host/organism_golden.h
 *
 * The hashes depend on the host libm (sinf/cosf/expf in the engines' table
 * setup) and are built with -ffp-contract=off so the optimisation level does
 * not change float results.
 */
#include "organism_engine.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test_support.h"

#define GOLDEN_CONFIGS 4
#define GOLDEN_SCENES ORGANISM_VISUAL_COUNT
#define GOLDEN_FRAMES 48
#define GOLDEN_CLEAR_FRAME 13
#define GOLDEN_PARAMS_FRAME 30 /* params switch to params_late from here */

typedef struct {
    const char *name;
    int width;
    int height;
    bool rotate_180;
    int particles;
    organism_params_t params;
    organism_params_t params_late; /* from GOLDEN_PARAMS_FRAME: a user edit */
    bool overlay; /* draw a controls overlay into each output, like the app */
} golden_config_t;

static const golden_config_t k_configs[GOLDEN_CONFIGS] = {
    { "panel-default", 1024, 600, true, 4096, { 100, 100, 60 }, { 140, 60, 35 }, false },
    { "panel-tuned", 1024, 600, true, 4096, { 230, 170, 90 }, { 80, 200, 95 }, true },
    { "small-upright", 250, 146, false, 512, { 100, 100, 60 }, { 100, 100, 0 }, true },
    { "small-notrail", 250, 146, true, 512, { 60, 30, 0 }, { 400, 10, 75 }, false },
};

#include "organism_golden.h"

static void *host_alloc(size_t size)
{
    return malloc(size);
}

static void host_free(void *ptr)
{
    free(ptr);
}

static uint64_t hash_pixels(const uint16_t *pixels, size_t count)
{
    uint64_t hash = 1469598103934665603ull;
    for (size_t i = 0; i < count; i++) {
        hash ^= (uint64_t)pixels[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

/* Frames 0..2 are silent (exercises the no-signal branches), then a loud,
 * moving signal: full 128-bin spectrum, 256-sample stereo wave, a dominant
 * frequency that sweeps through the cymatic modes (and once below 40 Hz). */
static void golden_audio(int frame, organism_audio_t *audio)
{
    memset(audio, 0, sizeof(*audio));
    if (frame < 3) {
        return;
    }
    const float t = (float)frame;
    audio->bass = 0.5f + 0.5f * sinf(t * 0.37f);
    audio->mid = 0.5f + 0.45f * sinf(t * 0.21f + 1.3f);
    audio->treble = 0.5f + 0.45f * sinf(t * 0.29f + 2.1f);
    audio->level = 0.55f + 0.45f * sinf(t * 0.17f);
    for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
        float v = 0.5f + 0.5f * sinf(t * (0.11f + (float)i * 0.01f) + (float)i);
        audio->bands[i] = (uint8_t)(v * 255.0f);
    }
    for (int i = 0; i < ORGANISM_SPECTRUM_BINS; i++) {
        float d = ((float)i - (20.0f + 3.0f * t)) / 14.0f;
        float v = 0.3f + 0.65f * expf(-d * d) +
                  0.2f * sinf(t * 0.31f + (float)i * 0.7f);
        v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
        audio->spectrum[i] = (uint8_t)(v * 255.0f);
    }
    audio->wave_count = frame == 7 ? 1 : ORGANISM_WAVE_SAMPLES;
    for (int i = 0; i < ORGANISM_WAVE_SAMPLES; i++) {
        float x = (float)i / (float)ORGANISM_WAVE_SAMPLES;
        audio->wave_l[i] = (int16_t)(26000.0f * sinf(t * 0.4f + x * (9.0f + t)));
        audio->wave_r[i] = (int16_t)(21000.0f * sinf(t * 0.4f + x * (9.0f + t) +
                                                    0.9f));
    }
    audio->dominant_hz = frame == 9 ? 25.0f : 60.0f * exp2f(t * 0.22f);
}

/* Untouched, a drag, a release, a second press (a new burst), one point far
 * outside the frame, then untouched again. */
static void golden_touch(const golden_config_t *cfg, int frame,
                         organism_touch_t *touch)
{
    touch->active = (frame >= 5 && frame < 14) || (frame >= 17 && frame < 26);
    float t = (float)frame;
    touch->x = (int16_t)(cfg->width / 2 + (int)(0.4f * (float)cfg->width * sinf(t * 0.5f)));
    touch->y = (int16_t)(cfg->height / 2 + (int)(0.35f * (float)cfg->height * cosf(t * 0.4f)));
    if (frame == 21) {
        touch->x = (int16_t)(cfg->width + 77);
        touch->y = -45;
    }
}

/* Rows covered by the overlay drawn after `frame`: the app's badge row,
 * and the open settings panel for a few frames. */
static int overlay_rows(const golden_config_t *cfg, int frame)
{
    return (frame >= 20 && frame < 25) ? cfg->height * 264 / 600
                                       : cfg->height * 52 / 600;
}

static void overlay_put(const golden_config_t *cfg, uint16_t *buf, int x, int y,
                        uint16_t color)
{
    if (cfg->rotate_180) {
        x = cfg->width - 1 - x;
        y = cfg->height - 1 - y;
    }
    buf[(size_t)y * (size_t)cfg->width + (size_t)x] = color;
}

/* What organism.c draws on top of the engine output after each step (the
 * next frame's trail source then contains it): five badges with sparse
 * "text" pixels, or a full-width panel fill. */
/* Draws the overlay and returns the logical rows it covered. */
static void draw_overlay(const golden_config_t *cfg, uint16_t *buf, int frame,
                         int *first_row, int *end_row)
{
    const int rows = overlay_rows(cfg, frame);
    const bool panel = rows > cfg->height * 52 / 600;
    const int top = cfg->height * 16 / 600;
    *first_row = panel ? 0 : top;
    *end_row = rows;
    for (int y = panel ? 0 : top; y < rows; y++) {
        for (int x = 0; x < cfg->width; x++) {
            const int badge = x * 5 / cfg->width;
            const int left = badge * cfg->width / 5 + cfg->width / 64;
            const int right = left + cfg->width / 7;
            uint16_t color;
            if (panel) {
                color = (uint16_t)(0x1082u + (unsigned)frame);
            } else if (x >= left && x < right) {
                color = (uint16_t)(0x2104u + (unsigned)badge * 0x0841u);
            } else {
                continue;
            }
            if (y == (top + rows) / 2 && x % 3 == 0) {
                color = 0xFFFFu;
            }
            overlay_put(cfg, buf, x, y, color);
        }
    }
}

/* Jobs in reverse order, alternating the worker: any dependency between
 * jobs or on the order of the calls changes the frame. */
static void run_reversed(void *user, organism_job_fn job, void *ctx, int count)
{
    (void)user;
    for (int i = count - 1; i >= 0; i--) {
        job(ctx, i, i & 1);
    }
}

typedef struct {
    organism_job_fn job;
    void *ctx;
    int count;
    atomic_int next;
} threaded_run_t;

static void *threaded_worker(void *arg)
{
    threaded_run_t *run = arg;
    int i;
    while ((i = atomic_fetch_add(&run->next, 1)) < run->count) {
        run->job(run->ctx, i, 1);
    }
    return NULL;
}

/* Two threads claiming jobs, like the firmware's second core. */
static void run_threaded(void *user, organism_job_fn job, void *ctx, int count)
{
    (void)user;
    threaded_run_t run = { .job = job, .ctx = ctx, .count = count };
    atomic_init(&run.next, 0);
    pthread_t helper;
    const bool started = pthread_create(&helper, NULL, threaded_worker, &run) == 0;
    int i;
    while ((i = atomic_fetch_add(&run.next, 1)) < count) {
        job(ctx, i, 0);
    }
    if (started) {
        pthread_join(helper, NULL);
    }
}

static const organism_parallel_t k_runners[] = {
    { NULL, NULL },
    { run_reversed, NULL },
    { run_threaded, NULL },
};
static const char *const k_runner_names[] = { "serial", "reversed", "threaded" };
#define GOLDEN_RUNNERS 3

static bool s_skip_overlay_report; /* negative check only */

static bool render_scene(const golden_config_t *cfg, int scene,
                         const organism_parallel_t *parallel,
                         uint64_t hashes[GOLDEN_FRAMES])
{
    const size_t pixels = (size_t)cfg->width * (size_t)cfg->height;
    uint16_t *buf[2] = { malloc(pixels * sizeof(uint16_t)),
                         malloc(pixels * sizeof(uint16_t)) };
    organism_engine_config_t ecfg = {
        .width = cfg->width,
        .height = cfg->height,
        .particle_count = cfg->particles,
        .buffers = { NULL, NULL, NULL },
        .alloc = host_alloc,
        .free = host_free,
        .seed = 0xC0FFEE00u + (uint32_t)scene,
        .rotate_180 = cfg->rotate_180,
        .parallel = *parallel,
    };
    organism_engine_t *engine = organism_engine_create(&ecfg);
    if (engine == NULL || buf[0] == NULL || buf[1] == NULL) {
        organism_engine_destroy(engine);
        free(buf[0]);
        free(buf[1]);
        return false;
    }
    /* Stale scan-out content: a renderer must never depend on it. */
    for (size_t i = 0; i < pixels; i++) {
        buf[0][i] = (uint16_t)(0xA5A5u ^ (i * 7919u));
        buf[1][i] = (uint16_t)(0x5A5Au + i * 104729u);
    }

    organism_engine_set_visual(engine, (organism_visual_t)scene);
    for (int frame = 0; frame < GOLDEN_FRAMES; frame++) {
        organism_audio_t audio;
        organism_touch_t touch;
        golden_audio(frame, &audio);
        golden_touch(cfg, frame, &touch);
        organism_engine_set_audio(engine, &audio);
        organism_engine_set_params(engine, frame < GOLDEN_PARAMS_FRAME
                                               ? &cfg->params
                                               : &cfg->params_late);
        organism_engine_set_touch(engine, &touch);
        uint16_t *dst = buf[frame & 1];
        const uint16_t *src = (frame == 0 || frame == GOLDEN_CLEAR_FRAME)
                                  ? NULL
                                  : buf[(frame + 1) & 1];
        organism_engine_step_into(engine, dst, src);
        hashes[frame] = hash_pixels(dst, pixels);
        if (cfg->overlay) {
            int y0;
            int y1;
            draw_overlay(cfg, dst, frame, &y0, &y1);
            if (!s_skip_overlay_report) {
                organism_engine_mark_overlay(engine, dst, y0, y1);
            }
        }
    }
    organism_engine_destroy(engine);
    free(buf[0]);
    free(buf[1]);
    return true;
}

static int generate(void)
{
    printf("/* Generated by test_organism_golden --generate; do not edit. */\n");
    printf("/* [config][scene][frame] FNV-1a 64 of each RGB565 frame. */\n");
    printf("static const uint64_t k_golden[%d][%d][%d] = {\n", GOLDEN_CONFIGS,
           GOLDEN_SCENES, GOLDEN_FRAMES);
    for (int c = 0; c < GOLDEN_CONFIGS; c++) {
        printf("    { /* %s */\n", k_configs[c].name);
        for (int s = 0; s < GOLDEN_SCENES; s++) {
            uint64_t hashes[GOLDEN_FRAMES];
            if (!render_scene(&k_configs[c], s, &k_runners[0], hashes)) {
                fprintf(stderr, "render failed\n");
                return 1;
            }
            printf("        { /* scene %d */\n", s);
            for (int f = 0; f < GOLDEN_FRAMES; f += 3) {
                printf("           ");
                for (int k = f; k < f + 3 && k < GOLDEN_FRAMES; k++) {
                    printf(" 0x%016llxull,", (unsigned long long)hashes[k]);
                }
                printf("\n");
            }
            printf("        },\n");
        }
        printf("    },\n");
    }
    printf("};\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--generate") == 0) {
        return generate();
    }
    for (int r = 0; r < GOLDEN_RUNNERS; r++) {
        for (int c = 0; c < GOLDEN_CONFIGS; c++) {
            for (int s = 0; s < GOLDEN_SCENES; s++) {
                uint64_t hashes[GOLDEN_FRAMES];
                bool ok = render_scene(&k_configs[c], s, &k_runners[r], hashes);
                CHECK(ok);
                if (!ok) {
                    continue;
                }
                int first_bad = -1;
                for (int f = 0; f < GOLDEN_FRAMES; f++) {
                    if (hashes[f] != k_golden[c][s][f]) {
                        first_bad = f;
                        break;
                    }
                }
                if (first_bad >= 0) {
                    fprintf(stderr,
                            "golden mismatch: runner=%s config=%s scene=%d first frame=%d\n",
                            k_runner_names[r], k_configs[c].name, s, first_bad);
                }
                CHECK(first_bad < 0);
            }
        }
    }
    /* The overlay report is load-bearing: without it CYMATIC blends the
     * badges per block and the frames differ. */
    s_skip_overlay_report = true;
    for (int c = 0; c < GOLDEN_CONFIGS; c++) {
        if (!k_configs[c].overlay) {
            continue;
        }
        uint64_t hashes[GOLDEN_FRAMES];
        CHECK(render_scene(&k_configs[c], ORGANISM_VISUAL_CYMATICS, &k_runners[0],
                           hashes));
        int differ = 0;
        for (int f = 0; f < GOLDEN_FRAMES; f++) {
            differ += hashes[f] != k_golden[c][ORGANISM_VISUAL_CYMATICS][f];
        }
        CHECK(differ > 0);
    }
    s_skip_overlay_report = false;
    return test_report("test_organism_golden");
}
