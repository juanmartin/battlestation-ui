#include "organism_engine.h"

#include "organism_fx.h"
#include "organism_audio_fx.h"
#include "organism_prof.h"

#include <math.h>
#include <string.h>

#define ORGANISM_MAX_PARTICLES 4096
#define ORGANISM_MAX_DIMENSION 8192
#define ORGANISM_FIELD_SIZE 96
#define ORGANISM_FIELD_CELLS (ORGANISM_FIELD_SIZE * ORGANISM_FIELD_SIZE)
#define ORGANISM_LATTICE_SIZE 8
#define ORGANISM_PALETTE_HUES 64
#define ORGANISM_PALETTE_ROWS 8
#define ORGANISM_BURST_FRAMES 26
#define ORGANISM_BURST_RADIUS 280
#define ORGANISM_BURST_RADIUS_SQ \
    (ORGANISM_BURST_RADIUS * ORGANISM_BURST_RADIUS)
#define ORGANISM_TWO_PI 6.283185307179586476925286766559
/* Logical rows per band in the DRIFT pass: the faded rows of one band
 * (2 x 64 KB with the source on the panel) stay cached while the particles
 * that land in them are drawn. */
#define ORGANISM_BAND_ROWS 16 /* two workers x (dst + src) bands stay in the 256 KB L2 */
#define ORGANISM_DRAW_TAIL 0x8000u /* bin entry flag: the particle's tail */

/*
 * One field cell. The vector is normalized to roughly 127 units so it can be
 * rotated and scaled with small integer math in the per-particle loop.
 */
typedef struct {
    int8_t x;
    int8_t y;
} organism_field_vec_t;

/*
 * Positions and velocities use 1/16 pixel units (Q12.4). A 1024x600 frame
 * needs 18 bits of position, so the position is int32_t while the velocity
 * fits comfortably in int16_t. The struct is 16 bytes on both host and target.
 */
typedef struct {
    int32_t x;
    int32_t y;
    int16_t vx;
    int16_t vy;
    uint8_t hue; /* 0..63 palette phase */
} organism_particle_t;

_Static_assert(sizeof(organism_particle_t) == 16,
               "organism particle must stay compact");

/* What one active particle draws this frame (logical pixel coordinates). */
typedef struct {
    int16_t x;
    int16_t y;
    int16_t tail_x; /* tail pixel, when has_tail */
    int16_t tail_y;
    uint16_t color;
    uint16_t halo; /* also the tail color */
    uint8_t has_tail;
} organism_draw_t;

struct organism_engine {
    organism_free_fn free_fn;
    int width;
    int height;
    size_t pixel_count;
    uint16_t *buffers[ORGANISM_BUFFER_COUNT];
    int front;
    int particle_count;
    organism_particle_t *particles;
    organism_draw_t *draws;   /* per active particle, this frame */
    uint16_t *bin_entries;    /* particle index (| ORGANISM_DRAW_TAIL) by band */
    uint16_t *bin_start;      /* bands + 1 offsets into bin_entries */
    int bands;
    organism_field_vec_t *field;
    organism_audio_fx_t *audio_fx;
    organism_fx_t *fx;
    organism_parallel_t parallel;
    organism_visual_t visual;
    organism_params_t params;
    bool clear_history;
    uint32_t rng;
    bool rotate_180;
    organism_audio_t audio;
    organism_audio_t smooth;
    int half_ticks; /* frame time in 1/60 s (see organism_engine_set_half_ticks) */
    organism_touch_t touch;
    int32_t touch_radius_sq;
    int glow_radius;
    int32_t burst_x;
    int32_t burst_y;
    int burst_age; /* 0 = idle, 1..ORGANISM_BURST_FRAMES while expanding */
    uint32_t field_scale_x;
    uint32_t field_scale_y;
    int16_t rot_cos[64];
    int16_t rot_sin[64];
    uint8_t rot_phase;
    uint8_t rot_tick;
    uint16_t palette[ORGANISM_PALETTE_ROWS * ORGANISM_PALETTE_HUES];
};

static uint32_t rng_next(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    *state = x;
    return x;
}

static float rng_unit(uint32_t *state)
{
    return (float)(rng_next(state) >> 8u) * (1.0f / 16777216.0f);
}

static float sanitize_unit(float value)
{
    if (!isfinite(value)) {
        return 0.0f;
    }
    if (value <= 0.0f) {
        return 0.0f;
    }
    if (value >= 1.0f) {
        return 1.0f;
    }
    return value;
}

static float smooth_toward(float current, float target, float factor)
{
    return sanitize_unit(current + (target - current) * factor);
}

/* smooth_toward() per 1/30 s step (factor) over half_ticks 1/60 s ticks:
 * whole steps first, then one half step whose factor h satisfies
 * (1 - h)^2 = 1 - factor. Two half-ticks are exactly one classic step. */
static float smooth_ticks(float current, float target, float factor,
                          float half_factor, int half_ticks)
{
    for (int i = 0; i < half_ticks / 2; i++) {
        current = smooth_toward(current, target, factor);
    }
    if (half_ticks % 2 != 0) {
        current = smooth_toward(current, target, half_factor);
    }
    return current;
}

static float field_lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

static void build_field(organism_field_vec_t *field, uint32_t *rng)
{
    float lx[ORGANISM_LATTICE_SIZE][ORGANISM_LATTICE_SIZE];
    float ly[ORGANISM_LATTICE_SIZE][ORGANISM_LATTICE_SIZE];

    for (int y = 0; y < ORGANISM_LATTICE_SIZE; y++) {
        for (int x = 0; x < ORGANISM_LATTICE_SIZE; x++) {
            float angle = rng_unit(rng) * (float)ORGANISM_TWO_PI;
            lx[y][x] = cosf(angle);
            ly[y][x] = sinf(angle);
        }
    }

    const float lattice = (float)ORGANISM_LATTICE_SIZE;
    const float size = (float)ORGANISM_FIELD_SIZE;

    for (int y = 0; y < ORGANISM_FIELD_SIZE; y++) {
        float gy = ((float)y + 0.5f) * lattice / size;
        int y0 = (int)gy;
        if (y0 >= ORGANISM_LATTICE_SIZE) {
            y0 = ORGANISM_LATTICE_SIZE - 1;
        }
        int y1 = (y0 + 1) & (ORGANISM_LATTICE_SIZE - 1);
        float fy = gy - (float)y0;
        fy = fy * fy * (3.0f - 2.0f * fy);
        float ny = ((float)y + 0.5f) * (2.0f / size) - 1.0f;

        for (int x = 0; x < ORGANISM_FIELD_SIZE; x++) {
            float gx = ((float)x + 0.5f) * lattice / size;
            int x0 = (int)gx;
            if (x0 >= ORGANISM_LATTICE_SIZE) {
                x0 = ORGANISM_LATTICE_SIZE - 1;
            }
            int x1 = (x0 + 1) & (ORGANISM_LATTICE_SIZE - 1);
            float fx = gx - (float)x0;
            fx = fx * fx * (3.0f - 2.0f * fx);

            float vx = field_lerp(field_lerp(lx[y0][x0], lx[y0][x1], fx),
                                  field_lerp(lx[y1][x0], lx[y1][x1], fx), fy);
            float vy = field_lerp(field_lerp(ly[y0][x0], ly[y0][x1], fx),
                                  field_lerp(ly[y1][x0], ly[y1][x1], fx), fy);

            /* A gentle swirl and radial breath keep the flow organism-like. */
            float nx = ((float)x + 0.5f) * (2.0f / size) - 1.0f;
            vx += -ny * 0.35f + nx * 0.10f;
            vy += nx * 0.35f + ny * 0.10f;

            float len = sqrtf(vx * vx + vy * vy);
            if (!(len > 1e-6f)) {
                vx = 1.0f;
                vy = 0.0f;
                len = 1.0f;
            }

            int ix = (int)(vx / len * 127.0f);
            int iy = (int)(vy / len * 127.0f);
            if (ix > 127) {
                ix = 127;
            } else if (ix < -127) {
                ix = -127;
            }
            if (iy > 127) {
                iy = 127;
            } else if (iy < -127) {
                iy = -127;
            }
            field[y * ORGANISM_FIELD_SIZE + x].x = (int8_t)ix;
            field[y * ORGANISM_FIELD_SIZE + x].y = (int8_t)iy;
        }
    }
}

static uint8_t lerp_u8(int a, int b, int step, int steps)
{
    return (uint8_t)(a + (b - a) * step / steps);
}

static uint16_t rgb565_from_u8(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void build_palette(uint16_t *palette)
{
    uint8_t base[ORGANISM_PALETTE_HUES][3];

    /* Cyan -> magenta -> amber, then mirror back so hue wraps smoothly. */
    for (int i = 0; i < 16; i++) {
        base[i][0] = lerp_u8(0, 240, i, 15);
        base[i][1] = lerp_u8(235, 60, i, 15);
        base[i][2] = lerp_u8(255, 255, i, 15);
    }
    for (int i = 0; i < 16; i++) {
        base[16 + i][0] = lerp_u8(240, 255, i, 15);
        base[16 + i][1] = lerp_u8(60, 180, i, 15);
        base[16 + i][2] = lerp_u8(255, 10, i, 15);
    }
    for (int i = 0; i < 32; i++) {
        base[32 + i][0] = base[31 - i][0];
        base[32 + i][1] = base[31 - i][1];
        base[32 + i][2] = base[31 - i][2];
    }

    for (int row = 0; row < ORGANISM_PALETTE_ROWS; row++) {
        for (int h = 0; h < ORGANISM_PALETTE_HUES; h++) {
            int r = (base[h][0] * row + 3) / 7;
            int g = (base[h][1] * row + 3) / 7;
            int b = (base[h][2] * row + 3) / 7;
            palette[row * ORGANISM_PALETTE_HUES + h] = rgb565_from_u8(r, g, b);
        }
    }
}

static void build_rotation(organism_engine_t *engine)
{
    for (int i = 0; i < 64; i++) {
        float angle = (float)ORGANISM_TWO_PI * (float)i / 64.0f;
        engine->rot_cos[i] = (int16_t)lrintf(cosf(angle) * 127.0f);
        engine->rot_sin[i] = (int16_t)lrintf(sinf(angle) * 127.0f);
    }
}

static void init_particles(organism_engine_t *engine)
{
    uint32_t x_limit = (uint32_t)engine->width << 4u;
    uint32_t y_limit = (uint32_t)engine->height << 4u;

    for (int i = 0; i < engine->particle_count; i++) {
        organism_particle_t *p = &engine->particles[i];
        p->x = (int32_t)(rng_next(&engine->rng) % x_limit);
        p->y = (int32_t)(rng_next(&engine->rng) % y_limit);
        p->vx = 0;
        p->vy = 0;
        p->hue = (uint8_t)(rng_next(&engine->rng) & 63u);
    }
}

static int32_t wrap_position(int32_t value, int32_t limit)
{
    if (value >= 0 && value < limit) {
        return value;
    }
    value %= limit;
    if (value < 0) {
        value += limit;
    }
    return value;
}

static inline void put_pixel(uint16_t *buffer, int width, int height,
                             int x, int y, uint16_t color)
{
    if ((unsigned)x < (unsigned)width && (unsigned)y < (unsigned)height) {
        buffer[(size_t)y * (size_t)width + (size_t)x] = color;
    }
}

/* Particle coordinates are logical; the panel-facing buffer may be 180°
 * rotated. This keeps the expensive 180° transform out of the copy loop. */
static inline void plot_pixel(organism_engine_t *engine, uint16_t *buffer,
                              int x, int y, uint16_t color)
{
    if (engine->rotate_180) {
        x = engine->width - 1 - x;
        y = engine->height - 1 - y;
    }
    put_pixel(buffer, engine->width, engine->height, x, y, color);
}

static inline uint16_t dim565(uint16_t color, int num, int den)
{
    if (num <= 0 || den <= 0) {
        return 0;
    }
    if (num >= den) {
        return color;
    }
    uint32_t r = ((color >> 11u) & 0x1Fu) * (uint32_t)num / (uint32_t)den;
    uint32_t g = ((color >> 5u) & 0x3Fu) * (uint32_t)num / (uint32_t)den;
    uint32_t b = (color & 0x1Fu) * (uint32_t)num / (uint32_t)den;
    return (uint16_t)((r << 11u) | (g << 5u) | b);
}

/* 2x2 dot keeps the ripple visible on the 1024x600 panel. */
static inline void plot_dot(organism_engine_t *engine, uint16_t *buffer,
                            int x, int y, uint16_t color)
{
    plot_pixel(engine, buffer, x, y, color);
    plot_pixel(engine, buffer, x + 1, y, color);
    plot_pixel(engine, buffer, x, y + 1, color);
    plot_pixel(engine, buffer, x + 1, y + 1, color);
}

/* Midpoint circle. The caller fades the color per frame for a soft trail. */
static void draw_ring(organism_engine_t *engine, uint16_t *buffer,
                      int cx, int cy, int radius, uint16_t color)
{
    if (radius <= 0) {
        return;
    }
    int x = radius;
    int y = 0;
    int err = 1 - radius;
    while (x >= y) {
        plot_dot(engine, buffer, cx + x, cy + y, color);
        plot_dot(engine, buffer, cx + y, cy + x, color);
        plot_dot(engine, buffer, cx - y, cy + x, color);
        plot_dot(engine, buffer, cx - x, cy + y, color);
        plot_dot(engine, buffer, cx - x, cy - y, color);
        plot_dot(engine, buffer, cx - y, cy - x, color);
        plot_dot(engine, buffer, cx + y, cy - x, color);
        plot_dot(engine, buffer, cx + x, cy - y, color);
        y++;
        if (err < 0) {
            err += 2 * y + 1;
        } else {
            x--;
            err += 2 * (y - x) + 1;
        }
    }
}

/*
 * A soft palette-shaded disc under the fingertip. It is redrawn every frame
 * and fades with the trails when the finger lifts, so it reads as a fluid
 * glow instead of a hard HUD element.
 */
static void draw_touch_glow(organism_engine_t *engine, uint16_t *buffer,
                            int cx, int cy, int row_begin, int row_end)
{
    const int radius = engine->glow_radius;
    const int radius_sq = radius * radius;
    const int hue = 4;

    for (int dy = -radius; dy <= radius; dy++) {
        int y = cy + dy;
        if ((unsigned)y >= (unsigned)engine->height || y < row_begin ||
            y >= row_end) {
            continue;
        }
        for (int dx = -radius; dx <= radius; dx++) {
            int dist_sq = dx * dx + dy * dy;
            if (dist_sq > radius_sq) {
                continue;
            }
            int level = (radius_sq - dist_sq) * 4 / radius_sq;
            if (level <= 0) {
                continue;
            }
            uint16_t color = engine->palette[level * ORGANISM_PALETTE_HUES +
                                             ((hue + level) & 63)];
            plot_pixel(engine, buffer, cx + dx, y, color);
        }
    }
}

/* Expanding shockwave. Two rings and the trail fade make the tap obvious. */
static void draw_burst(organism_engine_t *engine, uint16_t *buffer)
{
    const int age = engine->burst_age;
    if (age <= 0 || age > ORGANISM_BURST_FRAMES) {
        return;
    }

    const int fade = ORGANISM_BURST_FRAMES - age;
    if (fade <= 0) {
        return;
    }
    const int radius = 8 + age * 12;
    const uint16_t base = engine->palette[7 * ORGANISM_PALETTE_HUES + 12];

    draw_ring(engine, buffer, (int)engine->burst_x, (int)engine->burst_y,
              radius, dim565(base, fade, ORGANISM_BURST_FRAMES));
    if (radius > 24) {
        draw_ring(engine, buffer, (int)engine->burst_x, (int)engine->burst_y,
                  radius - 14,
                  dim565(base, fade / 2, ORGANISM_BURST_FRAMES));
    }
}

/* plot_pixel() limited to logical rows row_begin..row_end-1. */
static inline void plot_band(organism_engine_t *engine, uint16_t *buffer, int x,
                             int y, uint16_t color, int row_begin, int row_end)
{
    if (y >= row_begin && y < row_end) {
        plot_pixel(engine, buffer, x, y, color);
    }
}

/* One particle's body and halo, clipped to the band. The same pixels in the
 * same order as drawing it unclipped (the fingertip core of a small dot was
 * always painted over by its halo, so only the halo is drawn there). */
static void draw_particle(organism_engine_t *engine, uint16_t *dst,
                          const organism_draw_t *d, bool dense, int row_begin,
                          int row_end)
{
    const int x = d->x;
    const int y = d->y;
    const uint16_t color = d->color;
    const uint16_t halo = d->halo;
    if (dense) {
        /* A 3x3 core plus a wider cross makes loud passages read as a
         * noticeably fuller field, not just a brighter one. */
        for (int row = y - 1; row <= y + 1; row++) {
            plot_band(engine, dst, x - 1, row, color, row_begin, row_end);
            plot_band(engine, dst, x, row, color, row_begin, row_end);
            plot_band(engine, dst, x + 1, row, color, row_begin, row_end);
        }
        plot_band(engine, dst, x - 2, y, halo, row_begin, row_end);
        plot_band(engine, dst, x + 2, y, halo, row_begin, row_end);
        plot_band(engine, dst, x, y - 2, halo, row_begin, row_end);
        plot_band(engine, dst, x, y + 2, halo, row_begin, row_end);
    } else {
        plot_band(engine, dst, x, y, color, row_begin, row_end);
        plot_band(engine, dst, x + 1, y, color, row_begin, row_end);
        plot_band(engine, dst, x, y + 1, color, row_begin, row_end);
        plot_band(engine, dst, x + 1, y + 1, color, row_begin, row_end);

        plot_band(engine, dst, x - 1, y, halo, row_begin, row_end);
        plot_band(engine, dst, x + 2, y, halo, row_begin, row_end);
        plot_band(engine, dst, x, y - 1, halo, row_begin, row_end);
        plot_band(engine, dst, x, y + 2, halo, row_begin, row_end);
    }
}

/*
 * Copy the previous frame while applying a channel-safe 50% fade. The current
 * front buffer is never mutated: the display may still be scanning it, so
 * triple buffering requires copy + fade into the next buffer.
 */
static void fade_copy(const uint16_t *src, uint16_t *dst, size_t count)
{
    size_t i = 0;
    const bool aligned = (((uintptr_t)src & 3u) == 0u) && (((uintptr_t)dst & 3u) == 0u);
    if (aligned) {
        const uint32_t *s32 = (const uint32_t *)src;
        uint32_t *d32 = (uint32_t *)dst;
        const size_t words = count / 2u;
        for (size_t w = 0; w < words; w++) {
            d32[w] = (s32[w] >> 1u) & 0x7BEF7BEFu;
        }
        i = words * 2u;
    } else {
        for (; i + 1u < count; i += 2u) {
            uint32_t pair;
            memcpy(&pair, src + i, sizeof(pair));
            pair = (pair >> 1u) & 0x7BEF7BEFu;
            memcpy(dst + i, &pair, sizeof(pair));
        }
    }
    if (i < count) {
        dst[i] = (uint16_t)((src[i] >> 1u) & 0x7BEFu);
    }
}

organism_engine_t *organism_engine_create(const organism_engine_config_t *cfg)
{
    if (cfg == NULL || cfg->alloc == NULL || cfg->free == NULL) {
        return NULL;
    }
    if (cfg->width <= 0 || cfg->height <= 0 ||
        cfg->width > ORGANISM_MAX_DIMENSION ||
        cfg->height > ORGANISM_MAX_DIMENSION) {
        return NULL;
    }
    if (cfg->particle_count <= 0 || cfg->particle_count > ORGANISM_MAX_PARTICLES) {
        return NULL;
    }
    int buffer_count = 0;
    for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
        if (cfg->buffers[i] != NULL) {
            buffer_count++;
        }
    }
    if (buffer_count != 0 && buffer_count != (int)ORGANISM_BUFFER_COUNT) {
        return NULL;
    }

    organism_engine_t *engine = cfg->alloc(sizeof(*engine));
    if (engine == NULL) {
        return NULL;
    }
    memset(engine, 0, sizeof(*engine));

    engine->free_fn = cfg->free;
    engine->width = cfg->width;
    engine->height = cfg->height;
    engine->pixel_count = (size_t)cfg->width * (size_t)cfg->height;
    engine->particle_count = cfg->particle_count;
    for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
        engine->buffers[i] = cfg->buffers[i];
    }
    engine->front = 0;
    engine->rng = cfg->seed != 0 ? cfg->seed : 0x9E3779B9u;
    engine->rotate_180 = cfg->rotate_180;

    engine->particles = cfg->alloc((size_t)cfg->particle_count *
                                   sizeof(*engine->particles));
    if (engine->particles == NULL) {
        cfg->free(engine);
        return NULL;
    }
    engine->bands = (cfg->height + ORGANISM_BAND_ROWS - 1) / ORGANISM_BAND_ROWS;
    engine->draws = cfg->alloc((size_t)cfg->particle_count * sizeof(*engine->draws));
    /* Up to three entries per particle: body over two bands, and the tail. */
    engine->bin_entries = cfg->alloc((size_t)cfg->particle_count * 3u *
                                     sizeof(*engine->bin_entries));
    engine->bin_start = cfg->alloc(((size_t)engine->bands + 1u) *
                                   sizeof(*engine->bin_start));
    engine->field = cfg->alloc((size_t)ORGANISM_FIELD_CELLS *
                               sizeof(*engine->field));
    if (engine->field == NULL || engine->draws == NULL ||
        engine->bin_entries == NULL || engine->bin_start == NULL) {
        cfg->free(engine->field);
        cfg->free(engine->draws);
        cfg->free(engine->bin_entries);
        cfg->free(engine->bin_start);
        cfg->free(engine->particles);
        cfg->free(engine);
        return NULL;
    }
    engine->fx = organism_fx_create(cfg->width, cfg->height, cfg->rotate_180,
                                    engine->rng, cfg->alloc, cfg->free);
    if (engine->fx == NULL) {
        cfg->free(engine->field);
        cfg->free(engine->draws);
        cfg->free(engine->bin_entries);
        cfg->free(engine->bin_start);
        cfg->free(engine->particles);
        cfg->free(engine);
        return NULL;
    }
    engine->audio_fx = organism_audio_fx_create(
        cfg->width, cfg->height, cfg->rotate_180, cfg->alloc, cfg->free);
    if (engine->audio_fx == NULL) {
        organism_fx_destroy(engine->fx);
        cfg->free(engine->field);
        cfg->free(engine->draws);
        cfg->free(engine->bin_entries);
        cfg->free(engine->bin_start);
        cfg->free(engine->particles);
        cfg->free(engine);
        return NULL;
    }
    engine->parallel = cfg->parallel;
    organism_fx_set_parallel(engine->fx, &engine->parallel);
    organism_audio_fx_set_parallel(engine->audio_fx, &engine->parallel);
    engine->visual = ORGANISM_VISUAL_DRIFT;
    engine->half_ticks = 2;
    engine->params.gain = 100;
    engine->params.speed = 100;
    engine->params.trail = 60;

    size_t bytes = engine->pixel_count * sizeof(uint16_t);
    if (engine->buffers[0] != NULL) {
        for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
            memset(engine->buffers[i], 0, bytes);
        }
    }

    engine->field_scale_x = ((uint32_t)ORGANISM_FIELD_SIZE << 16u) /
                            (uint32_t)engine->width;
    engine->field_scale_y = ((uint32_t)ORGANISM_FIELD_SIZE << 16u) /
                            (uint32_t)engine->height;

    int short_side = engine->width < engine->height ? engine->width
                                                     : engine->height;
    int radius = short_side / 3;
    if (radius < 24) {
        radius = 24;
    }
    engine->touch_radius_sq = (int32_t)radius * (int32_t)radius;
    engine->glow_radius = short_side / 12;
    if (engine->glow_radius < 16) {
        engine->glow_radius = 16;
    } else if (engine->glow_radius > 56) {
        engine->glow_radius = 56;
    }

    build_field(engine->field, &engine->rng);
    build_palette(engine->palette);
    build_rotation(engine);
    init_particles(engine);

    return engine;
}

void organism_engine_destroy(organism_engine_t *engine)
{
    if (engine == NULL) {
        return;
    }
    organism_free_fn free_fn = engine->free_fn;
    organism_audio_fx_destroy(engine->audio_fx);
    organism_fx_destroy(engine->fx);
    free_fn(engine->particles);
    free_fn(engine->draws);
    free_fn(engine->bin_entries);
    free_fn(engine->bin_start);
    free_fn(engine->field);
    free_fn(engine);
}

void organism_engine_set_audio(organism_engine_t *engine, const organism_audio_t *audio)
{
    if (engine == NULL || audio == NULL) {
        return;
    }
    engine->audio = *audio;
    engine->audio.bass = sanitize_unit(audio->bass);
    engine->audio.mid = sanitize_unit(audio->mid);
    engine->audio.treble = sanitize_unit(audio->treble);
    engine->audio.level = sanitize_unit(audio->level);
    if (!isfinite(engine->audio.dominant_hz) || engine->audio.dominant_hz < 0.0f) {
        engine->audio.dominant_hz = 0.0f;
    }
    if (engine->audio.wave_count > ORGANISM_WAVE_SAMPLES) {
        engine->audio.wave_count = ORGANISM_WAVE_SAMPLES;
    }
}

void organism_engine_set_visual(organism_engine_t *engine,
                                organism_visual_t visual)
{
    if (engine == NULL || visual < 0 || visual >= ORGANISM_VISUAL_COUNT ||
        visual == engine->visual) {
        return;
    }
    engine->visual = visual;
    engine->clear_history = true;
    organism_fx_reset(engine->fx, visual);
    organism_audio_fx_reset(engine->audio_fx, visual);
}

organism_visual_t organism_engine_get_visual(const organism_engine_t *engine)
{
    return engine != NULL ? engine->visual : ORGANISM_VISUAL_DRIFT;
}

bool organism_visual_time_based(organism_visual_t visual)
{
    return visual == ORGANISM_VISUAL_SPECTROGRAM;
}

void organism_engine_set_half_ticks(organism_engine_t *engine, int half_ticks)
{
    if (engine == NULL) {
        return;
    }
    engine->half_ticks = half_ticks < 1 ? 1 : (half_ticks > 8 ? 8 : half_ticks);
    organism_audio_fx_set_half_ticks(engine->audio_fx, engine->half_ticks);
}

void organism_engine_set_params(organism_engine_t *engine,
                                const organism_params_t *params)
{
    if (engine == NULL) {
        return;
    }
    organism_params_t clean = { 100, 100, 60 };
    if (params != NULL) {
        clean = *params;
    }
    if (clean.gain < 25) {
        clean.gain = 25;
    } else if (clean.gain > 400) {
        clean.gain = 400;
    }
    if (clean.speed < 10) {
        clean.speed = 10;
    } else if (clean.speed > 200) {
        clean.speed = 200;
    }
    if (clean.trail < 0) {
        clean.trail = 0;
    } else if (clean.trail > 95) {
        clean.trail = 95;
    }
    engine->params = clean;
}

static uint8_t scale_audio_u8(uint8_t value, int gain)
{
    int scaled = value * gain / 100;
    return (uint8_t)(scaled > 255 ? 255 : scaled);
}

static int16_t scale_audio_sample(int16_t value, int gain)
{
    int32_t scaled = (int32_t)value * gain / 100;
    if (scaled > INT16_MAX) {
        return INT16_MAX;
    }
    if (scaled < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)scaled;
}

void organism_engine_set_touch(organism_engine_t *engine, const organism_touch_t *touch)
{
    if (engine == NULL) {
        return;
    }
    if (touch == NULL || !touch->active) {
        engine->touch.active = false;
        engine->touch.x = 0;
        engine->touch.y = 0;
        return;
    }

    const bool press_edge = !engine->touch.active;
    engine->touch.active = true;
    engine->touch.x = touch->x;
    engine->touch.y = touch->y;

    if (press_edge) {
        int x = touch->x;
        int y = touch->y;
        if (x < 0) {
            x = 0;
        } else if (x >= engine->width) {
            x = engine->width - 1;
        }
        if (y < 0) {
            y = 0;
        } else if (y >= engine->height) {
            y = engine->height - 1;
        }
        engine->burst_x = x;
        engine->burst_y = y;
        engine->burst_age = 1;
    }
}

typedef struct {
    organism_engine_t *engine;
    uint16_t *dst;
    const uint16_t *src;
    bool touch_active;
    int touch_x;
    int touch_y;
    bool dense;
} organism_drift_job_t;

/* One band: fade copy, then the glow and the band's binned draws in particle
 * order while the band is cache resident. Bands write disjoint rows. */
static void drift_band_job(void *ctx, int b, int worker)
{
    (void)worker;
    const organism_drift_job_t *job = ctx;
    organism_engine_t *engine = job->engine;
    uint16_t *dst = job->dst;
    const uint16_t *start = engine->bin_start;
    const size_t row_pixels = (size_t)engine->width;
    const int row_begin = b * ORGANISM_BAND_ROWS;
    const int row_end = row_begin + ORGANISM_BAND_ROWS < engine->height
                            ? row_begin + ORGANISM_BAND_ROWS
                            : engine->height;
    /* The band's logical rows are one contiguous physical range. */
    const int phys_first = engine->rotate_180 ? engine->height - row_end
                                              : row_begin;
    const size_t offset = (size_t)phys_first * row_pixels;
    const size_t count = (size_t)(row_end - row_begin) * row_pixels;
    /* Bench: fade time of worker 0 (the whole frame on one core). */
    ORGANISM_PROF_BEGIN(prof_fade);
    if (job->src != NULL) {
        fade_copy(job->src + offset, dst + offset, count);
    } else {
        memset(dst + offset, 0, count * sizeof(uint16_t));
    }
    if (worker == 0) {
        ORGANISM_PROF_END(prof_fade, ORGANISM_PROF_TRAIL);
    }

    if (job->touch_active) {
        draw_touch_glow(engine, dst, job->touch_x, job->touch_y, row_begin,
                        row_end);
    }
    const uint16_t first_entry = b == 0 ? 0 : start[b - 1];
    for (uint16_t e = first_entry; e < start[b]; e++) {
        const uint16_t entry = engine->bin_entries[e];
        const organism_draw_t *d =
            &engine->draws[entry & (uint16_t)~ORGANISM_DRAW_TAIL];
        if ((entry & ORGANISM_DRAW_TAIL) != 0u) {
            plot_band(engine, dst, d->tail_x, d->tail_y, d->halo, row_begin,
                      row_end);
        } else {
            draw_particle(engine, dst, d, job->dense, row_begin, row_end);
        }
    }
}

static void render_frame(organism_engine_t *engine, uint16_t *dst, const uint16_t *src)
{
    if (engine == NULL || dst == NULL) {
        return;
    }
    if (engine->clear_history) {
        src = NULL;
        engine->clear_history = false;
    }

    /* 1 - sqrt(1 - factor): the same smoothing per 1/60 s. */
    const float bass_half = 0.19377422f;   /* factor 0.35 */
    const float other_half = 0.13397460f;  /* factor 0.25 */
    const int ticks = engine->half_ticks;
    engine->smooth.bass = smooth_ticks(engine->smooth.bass, engine->audio.bass,
                                       0.35f, bass_half, ticks);
    engine->smooth.mid = smooth_ticks(engine->smooth.mid, engine->audio.mid,
                                      0.25f, other_half, ticks);
    engine->smooth.treble = smooth_ticks(engine->smooth.treble,
                                         engine->audio.treble, 0.25f,
                                         other_half, ticks);
    engine->smooth.level = smooth_ticks(engine->smooth.level, engine->audio.level,
                                        0.25f, other_half, ticks);

    const float gain = (float)engine->params.gain / 100.0f;
    const float bass = sanitize_unit(engine->smooth.bass * gain);
    const float mid = sanitize_unit(engine->smooth.mid * gain);
    const float treble = sanitize_unit(engine->smooth.treble * gain);
    const float level = sanitize_unit(engine->smooth.level * gain);

    if (engine->visual != ORGANISM_VISUAL_DRIFT) {
        organism_audio_t fx_audio = engine->audio;
        fx_audio.bass = bass;
        fx_audio.mid = mid;
        fx_audio.treble = treble;
        fx_audio.level = level;
        for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
            fx_audio.bands[i] = scale_audio_u8(fx_audio.bands[i],
                                               engine->params.gain);
        }
        for (int i = 0; i < ORGANISM_SPECTRUM_BINS; i++) {
            fx_audio.spectrum[i] = scale_audio_u8(fx_audio.spectrum[i],
                                                  engine->params.gain);
        }
        for (int i = 0; i < fx_audio.wave_count; i++) {
            fx_audio.wave_l[i] = scale_audio_sample(fx_audio.wave_l[i],
                                                    engine->params.gain);
            fx_audio.wave_r[i] = scale_audio_sample(fx_audio.wave_r[i],
                                                    engine->params.gain);
        }
        if (engine->visual >= ORGANISM_VISUAL_OSCILLOGRAM) {
            organism_audio_fx_render(engine->audio_fx, &fx_audio, &engine->touch,
                                     &engine->params, dst, src);
        } else {
            organism_fx_render(engine->fx, &fx_audio, &engine->touch, dst);
        }
        return;
    }

    int32_t speed_q4 = 8 + (int32_t)(bass * 44.0f + mid * 18.0f + 0.5f);
    /* Loudness brings more of the particle pool into play. The rest of the
     * pool keeps its position and resumes when the level rises again. */
    int active_count = engine->particle_count / 4 +
                       (int)(level * (float)engine->particle_count * 0.75f + 0.5f);
    if (active_count > engine->particle_count) {
        active_count = engine->particle_count;
    }
    int hue_shift = (int)(treble * 63.0f + 0.5f) & 63;
    int row = 5; /* fixed brightness; audio changes density, not glare */
    const bool dense = level > 0.55f;
    bool repel = bass > 0.62f;

    int16_t rc = engine->rot_cos[engine->rot_phase];
    int16_t rs = engine->rot_sin[engine->rot_phase];
    int32_t kc = ((int32_t)rc * speed_q4) / 128;
    int32_t ks = ((int32_t)rs * speed_q4) / 128;
    if (++engine->rot_tick >= 5u) {
        engine->rot_tick = 0;
        engine->rot_phase = (uint8_t)((engine->rot_phase + 1u) & 63u);
    }

    bool touch_active = engine->touch.active;
    int touch_x = 0;
    int touch_y = 0;
    if (touch_active) {
        touch_x = engine->touch.x;
        touch_y = engine->touch.y;
        if (touch_x < 0) {
            touch_x = 0;
        } else if (touch_x >= engine->width) {
            touch_x = engine->width - 1;
        }
        if (touch_y < 0) {
            touch_y = 0;
        } else if (touch_y >= engine->height) {
            touch_y = engine->height - 1;
        }
    }

    const int32_t max_x = (int32_t)engine->width << 4;
    const int32_t max_y = (int32_t)engine->height << 4;
    const bool burst_active = engine->burst_age > 0;
    const int32_t burst_left = ORGANISM_BURST_FRAMES - engine->burst_age;

    /*
     * Move every active particle first and note what it draws. Drawing
     * straight into the faded frame missed the cache on almost every
     * particle; instead the particles are binned by band and each band is
     * faded and drawn while it is cached. A pixel's writes all happen in its
     * band, in the original order (fade, glow, particles by index, tail
     * after body), so the frame is identical.
     */
    for (int i = 0; i < active_count; i++) {
        organism_particle_t *p = &engine->particles[i];

        int32_t px = p->x >> 4;
        int32_t py = p->y >> 4;

        uint32_t fx = ((uint32_t)px * engine->field_scale_x) >> 16u;
        uint32_t fy = ((uint32_t)py * engine->field_scale_y) >> 16u;
        if (fx >= ORGANISM_FIELD_SIZE) {
            fx = ORGANISM_FIELD_SIZE - 1u;
        }
        if (fy >= ORGANISM_FIELD_SIZE) {
            fy = ORGANISM_FIELD_SIZE - 1u;
        }
        const organism_field_vec_t *fv =
            &engine->field[(size_t)fy * ORGANISM_FIELD_SIZE + fx];

        /* Rotate the sampled field vector and apply bass-driven speed. */
        int32_t tvx = ((int32_t)fv->x * kc - (int32_t)fv->y * ks) / 128;
        int32_t tvy = ((int32_t)fv->x * ks + (int32_t)fv->y * kc) / 128;
        int32_t push_x = 0;
        int32_t push_y = 0;
        int32_t p_touch_dist_sq = INT32_MAX;

        if (touch_active) {
            int32_t dx = (int32_t)touch_x - px;
            int32_t dy = (int32_t)touch_y - py;
            int32_t dist_sq = dx * dx + dy * dy;
            p_touch_dist_sq = dist_sq;
            if (dist_sq < engine->touch_radius_sq) {
                int32_t falloff_q8 =
                    (engine->touch_radius_sq - dist_sq) * 256 /
                    engine->touch_radius_sq;
                int32_t inward_x = dx * falloff_q8 / 384;
                int32_t inward_y = dy * falloff_q8 / 384;
                int32_t swirl_x = -dy * falloff_q8 / 256;
                int32_t swirl_y = dx * falloff_q8 / 256;
                if (repel) {
                    push_x = -inward_x;
                    push_y = -inward_y;
                } else {
                    push_x = inward_x + swirl_x;
                    push_y = inward_y + swirl_y;
                }
            }
        }

        if (burst_active) {
            int32_t dx = px - engine->burst_x;
            int32_t dy = py - engine->burst_y;
            int32_t dist_sq = dx * dx + dy * dy;
            if (dist_sq < ORGANISM_BURST_RADIUS_SQ) {
                int32_t falloff_q8 =
                    (ORGANISM_BURST_RADIUS_SQ - dist_sq) * 256 /
                    ORGANISM_BURST_RADIUS_SQ;
                int32_t impulse = burst_left * 5;
                push_x += dx * impulse * falloff_q8 / 98304;
                push_y += dy * impulse * falloff_q8 / 98304;
                push_x += -dy * impulse * falloff_q8 / 65536;
                push_y += dx * impulse * falloff_q8 / 65536;
            }
        }

        if (push_x > 240) {
            push_x = 240;
        } else if (push_x < -240) {
            push_x = -240;
        }
        if (push_y > 240) {
            push_y = 240;
        } else if (push_y < -240) {
            push_y = -240;
        }

        if (tvx > 512) {
            tvx = 512;
        } else if (tvx < -512) {
            tvx = -512;
        }
        if (tvy > 512) {
            tvy = 512;
        } else if (tvy < -512) {
            tvy = -512;
        }

        int32_t nvx = (int32_t)p->vx + (tvx - (int32_t)p->vx) / 4 + push_x;
        int32_t nvy = (int32_t)p->vy + (tvy - (int32_t)p->vy) / 4 + push_y;
        p->vx = (int16_t)nvx;
        p->vy = (int16_t)nvy;

        p->x = wrap_position(p->x + p->vx, max_x);
        p->y = wrap_position(p->y + p->vy, max_y);

        int hue = (p->hue + hue_shift) & 63;
        int particle_row = row;
        if (p_touch_dist_sq < engine->touch_radius_sq) {
            particle_row += 2;
            if (particle_row > ORGANISM_PALETTE_ROWS - 1) {
                particle_row = ORGANISM_PALETTE_ROWS - 1;
            }
        }
        int halo_row = particle_row > 2 ? particle_row - 2 : 1;
        organism_draw_t *d = &engine->draws[i];
        d->x = (int16_t)(p->x >> 4);
        d->y = (int16_t)(p->y >> 4);
        d->color = engine->palette[particle_row * ORGANISM_PALETTE_HUES + hue];
        d->halo = engine->palette[halo_row * ORGANISM_PALETTE_HUES + hue];
        /* A dim tail pixel helps fast particles read as short segments. */
        d->has_tail = p->vx > 16 || p->vx < -16 || p->vy > 16 || p->vy < -16;
        if (d->has_tail) {
            int32_t tx = wrap_position(p->x - (int32_t)p->vx * 2, max_x);
            int32_t ty = wrap_position(p->y - (int32_t)p->vy * 2, max_y);
            d->tail_x = (int16_t)(tx >> 4);
            d->tail_y = (int16_t)(ty >> 4);
        }
    }

    /* Bin by band (stable: entries stay in particle order). */
    const int bands = engine->bands;
    const int reach_up = dense ? 2 : 1; /* body rows y - reach_up .. y + 2 */
    uint16_t *start = engine->bin_start;
    memset(start, 0, ((size_t)bands + 1u) * sizeof(*start));
    for (int i = 0; i < active_count; i++) {
        const organism_draw_t *d = &engine->draws[i];
        int first = (d->y - reach_up) / ORGANISM_BAND_ROWS;
        int last = (d->y + 2) / ORGANISM_BAND_ROWS;
        first = first < 0 ? 0 : first;
        last = last >= bands ? bands - 1 : last;
        for (int b = first; b <= last; b++) {
            start[b + 1]++;
        }
        if (d->has_tail) {
            start[d->tail_y / ORGANISM_BAND_ROWS + 1]++;
        }
    }
    for (int b = 0; b < bands; b++) {
        start[b + 1] = (uint16_t)(start[b + 1] + start[b]);
    }
    for (int i = 0; i < active_count; i++) {
        const organism_draw_t *d = &engine->draws[i];
        int first = (d->y - reach_up) / ORGANISM_BAND_ROWS;
        int last = (d->y + 2) / ORGANISM_BAND_ROWS;
        first = first < 0 ? 0 : first;
        last = last >= bands ? bands - 1 : last;
        int tail_band = d->has_tail ? d->tail_y / ORGANISM_BAND_ROWS : -1;
        for (int b = first; b <= last; b++) {
            engine->bin_entries[start[b]++] = (uint16_t)i;
        }
        if (tail_band >= 0) {
            engine->bin_entries[start[tail_band]++] =
                (uint16_t)((unsigned)i | ORGANISM_DRAW_TAIL);
        }
    }
    /* start[b] now ends band b; band b begins where band b - 1 ended. */

    organism_drift_job_t job = {
        .engine = engine,
        .dst = dst,
        .src = src,
        .touch_active = touch_active,
        .touch_x = touch_x,
        .touch_y = touch_y,
        .dense = dense,
    };
    organism_parallel_for(&engine->parallel, drift_band_job, &job, bands);

    if (burst_active) {
        draw_burst(engine, dst);
        engine->burst_age++;
        if (engine->burst_age > ORGANISM_BURST_FRAMES) {
            engine->burst_age = 0;
        }
    }
}

int organism_engine_step(organism_engine_t *engine)
{
    if (engine == NULL || engine->buffers[0] == NULL) {
        return -1;
    }
    const int next = (int)((unsigned)(engine->front + 1) % ORGANISM_BUFFER_COUNT);
    render_frame(engine, engine->buffers[next], engine->buffers[engine->front]);
    engine->front = next;
    return next;
}

void organism_engine_step_into(organism_engine_t *engine, uint16_t *dst,
                               const uint16_t *src)
{
    render_frame(engine, dst, src);
}

void organism_engine_mark_overlay(organism_engine_t *engine,
                                  const uint16_t *frame, int y0, int y1)
{
    if (engine == NULL || y1 <= y0) {
        return;
    }
    organism_audio_fx_mark_overlay(engine->audio_fx, frame, y0, y1);
}

const uint16_t *organism_engine_buffer(const organism_engine_t *engine, int index)
{
    if (engine == NULL || engine->buffers[0] == NULL ||
        index < 0 || index >= (int)ORGANISM_BUFFER_COUNT) {
        return NULL;
    }
    return engine->buffers[index];
}
