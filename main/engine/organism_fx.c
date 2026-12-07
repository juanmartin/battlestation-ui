#include "organism_fx.h"
#include "organism_raster.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FX_CELL_SIZE 8
#define FX_BLOCK_SIZE 4
#define FX_SIN_SIZE 256
#define FX_SIN_MASK (FX_SIN_SIZE - 1)
#define FX_FIELD_MAX 1023
#define FX_BLOBS 10
#define FX_TWO_PI 6.283185307179586476925286766559
#define FX_JOB_ROWS 32 /* rows per parallel job, a multiple of FX_BLOCK_SIZE */

typedef struct {
    uint8_t at;
    uint8_t r;
    uint8_t g;
    uint8_t b;
} fx_color_stop_t;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t vx;
    int32_t vy;
    uint8_t phase;
} fx_blob_t;

struct organism_fx {
    int width;
    int height;
    int grid_w;
    int grid_h;
    int cells;
    bool rotate_180;
    organism_free_fn free_fn;
    organism_visual_t visual;
    uint32_t rng;
    uint32_t tick;
    int16_t sin_table[FX_SIN_SIZE];
    int16_t *a;
    int16_t *b;
    int16_t *c;
    int16_t bands[ORGANISM_AUDIO_BANDS];
    fx_blob_t blobs[FX_BLOBS];
    uint16_t palettes[ORGANISM_VISUAL_SPECTRA + 1][256];
    organism_parallel_t parallel;
    /* Scratch per worker (see organism_parallel_t). */
    uint16_t *line[ORGANISM_MAX_WORKERS];   /* one physical row */
    uint16_t *blocks[ORGANISM_MAX_WORKERS]; /* a color per 4-pixel block */
    int32_t *columns; /* aurora: per block column and layer terms */
};

static int clamp_int(int value, int low, int high)
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

static uint32_t fx_random(organism_fx_t *fx)
{
    uint32_t x = fx->rng;
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    fx->rng = x;
    return x;
}

static int fx_sin(const organism_fx_t *fx, uint32_t phase)
{
    return fx->sin_table[phase & FX_SIN_MASK];
}

static uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void build_gradient(uint16_t *palette, const fx_color_stop_t *stops,
                           int stop_count)
{
    int stop = 0;
    for (int i = 0; i < 256; i++) {
        while (stop + 1 < stop_count - 1 && i > stops[stop + 1].at) {
            stop++;
        }
        const fx_color_stop_t *left = &stops[stop];
        const fx_color_stop_t *right = &stops[stop + 1];
        int span = right->at - left->at;
        int offset = i - left->at;
        if (span <= 0) {
            offset = 0;
            span = 1;
        }
        offset = clamp_int(offset, 0, span);
        int r = left->r + (right->r - left->r) * offset / span;
        int g = left->g + (right->g - left->g) * offset / span;
        int b = left->b + (right->b - left->b) * offset / span;
        palette[i] = rgb565(r, g, b);
    }
}

static void build_palettes(organism_fx_t *fx)
{
    static const fx_color_stop_t ink[] = {
        { 0, 0, 0, 0 }, { 64, 18, 10, 55 }, { 128, 65, 20, 135 },
        { 192, 0, 185, 205 }, { 255, 255, 225, 245 },
    };
    static const fx_color_stop_t ripple[] = {
        { 0, 0, 0, 0 }, { 64, 2, 9, 30 }, { 128, 5, 40, 68 },
        { 192, 10, 175, 205 }, { 255, 225, 255, 255 },
    };
    static const fx_color_stop_t aurora[] = {
        { 0, 0, 0, 0 }, { 64, 8, 12, 45 }, { 128, 45, 20, 105 },
        { 192, 0, 190, 145 }, { 255, 200, 255, 225 },
    };
    static const fx_color_stop_t bloom[] = {
        { 0, 0, 0, 0 }, { 64, 35, 6, 60 }, { 128, 145, 18, 130 },
        { 192, 255, 115, 40 }, { 255, 255, 245, 205 },
    };
    static const fx_color_stop_t spectra[] = {
        { 0, 0, 0, 0 }, { 64, 5, 20, 65 }, { 128, 25, 105, 180 },
        { 192, 235, 45, 145 }, { 255, 255, 235, 135 },
    };
    static const fx_color_stop_t *colors[ORGANISM_VISUAL_SPECTRA + 1] = {
        ink, ink, ripple, aurora, bloom, spectra,
    };

    for (int i = 0; i <= ORGANISM_VISUAL_SPECTRA; i++) {
        build_gradient(fx->palettes[i], colors[i], 5);
    }
}

static int sample_field(const organism_fx_t *fx, const int16_t *field,
                        int x, int y)
{
    int gx = x / FX_CELL_SIZE;
    int gy = y / FX_CELL_SIZE;
    int fx_part = x & (FX_CELL_SIZE - 1);
    int fy_part = y & (FX_CELL_SIZE - 1);
    int gx1 = gx + 1 < fx->grid_w ? gx + 1 : gx;
    int gy1 = gy + 1 < fx->grid_h ? gy + 1 : gy;
    int row0 = gy * fx->grid_w;
    int row1 = gy1 * fx->grid_w;
    int top = field[row0 + gx] * (FX_CELL_SIZE - fx_part) +
              field[row0 + gx1] * fx_part;
    int bottom = field[row1 + gx] * (FX_CELL_SIZE - fx_part) +
                 field[row1 + gx1] * fx_part;
    return (top * (FX_CELL_SIZE - fy_part) + bottom * fy_part + 32) / 64;
}

/* Writes one block row (4 logical rows, fewer at the bottom edge) of
 * block colors as whole physical rows. */
static void write_block_row(const organism_fx_t *fx, uint16_t *dst, int y,
                            int worker)
{
    organism_expand_blocks(fx->line[worker], fx->blocks[worker], fx->width,
                           fx->rotate_180);
    const int rows = fx->height - y < FX_BLOCK_SIZE ? fx->height - y
                                                    : FX_BLOCK_SIZE;
    for (int r = 0; r < rows; r++) {
        memcpy(organism_phys_row(dst, fx->width, fx->height, fx->rotate_180,
                                 y + r),
               fx->line[worker], (size_t)fx->width * sizeof(uint16_t));
    }
}

static int job_count(const organism_fx_t *fx)
{
    return (fx->height + FX_JOB_ROWS - 1) / FX_JOB_ROWS;
}

/* Logical rows of job index: [*y0, return value). */
static int job_rows(const organism_fx_t *fx, int index, int *y0)
{
    *y0 = index * FX_JOB_ROWS;
    return *y0 + FX_JOB_ROWS < fx->height ? *y0 + FX_JOB_ROWS : fx->height;
}

typedef struct {
    const organism_fx_t *fx;
    const int16_t *field;
    const uint16_t *palette;
    int bias;
    int divisor;
    uint16_t *dst;
} fx_field_job_t;

static void field_job(void *ctx, int index, int worker)
{
    const fx_field_job_t *job = ctx;
    const organism_fx_t *fx = job->fx;
    const int blocks = (fx->width + FX_BLOCK_SIZE - 1) / FX_BLOCK_SIZE;
    uint16_t *block_colors = fx->blocks[worker];
    int y0;
    const int y1 = job_rows(fx, index, &y0);
    for (int y = y0; y < y1; y += FX_BLOCK_SIZE) {
        for (int bx = 0; bx < blocks; bx++) {
            int value = sample_field(fx, job->field, bx * FX_BLOCK_SIZE, y) /
                            job->divisor +
                        job->bias;
            block_colors[bx] = job->palette[clamp_int(value, 0, 255)];
        }
        write_block_row(fx, job->dst, y, worker);
    }
}

static void render_field(const organism_fx_t *fx, const int16_t *field,
                         organism_visual_t visual, int bias, int divisor,
                         uint16_t *dst)
{
    fx_field_job_t job = {
        .fx = fx,
        .field = field,
        .palette = fx->palettes[visual],
        .bias = bias,
        .divisor = divisor,
        .dst = dst,
    };
    organism_parallel_for(&fx->parallel, field_job, &job, job_count(fx));
}

static void add_light(organism_fx_t *fx, int16_t *field, int cx, int cy,
                      int radius, int amount)
{
    for (int y = cy - radius; y <= cy + radius; y++) {
        if (y < 0 || y >= fx->grid_h) {
            continue;
        }
        for (int x = cx - radius; x <= cx + radius; x++) {
            if (x < 0 || x >= fx->grid_w) {
                continue;
            }
            int dx = x - cx;
            int dy = y - cy;
            int distance_sq = dx * dx + dy * dy;
            int radius_sq = radius * radius;
            if (distance_sq > radius_sq) {
                continue;
            }
            int index = y * fx->grid_w + x;
            int add = amount * (radius_sq - distance_sq) / (radius_sq + 1);
            field[index] = (int16_t)clamp_int(field[index] + add, 0, FX_FIELD_MAX);
        }
    }
}

static int wrap_q8(int value, int limit)
{
    value %= limit;
    return value < 0 ? value + limit : value;
}

static int sample_advected(const organism_fx_t *fx, const int16_t *field,
                           int x_q8, int y_q8)
{
    int width_q8 = fx->grid_w << 8;
    int height_q8 = fx->grid_h << 8;
    x_q8 = wrap_q8(x_q8, width_q8);
    y_q8 = wrap_q8(y_q8, height_q8);
    int x = x_q8 >> 8;
    int y = y_q8 >> 8;
    int x1 = (x + 1) % fx->grid_w;
    int y1 = (y + 1) % fx->grid_h;
    int rx = x_q8 & 255;
    int ry = y_q8 & 255;
    int top = field[y * fx->grid_w + x] * (256 - rx) +
              field[y * fx->grid_w + x1] * rx;
    int bottom = field[y1 * fx->grid_w + x] * (256 - rx) +
                 field[y1 * fx->grid_w + x1] * rx;
    return (top * (256 - ry) + bottom * ry + 32768) >> 16;
}

static int field_at(const organism_fx_t *fx, const int16_t *field, int x, int y)
{
    x = clamp_int(x, 0, fx->grid_w - 1);
    y = clamp_int(y, 0, fx->grid_h - 1);
    return field[y * fx->grid_w + x];
}

static void render_ink(organism_fx_t *fx, const organism_audio_t *audio,
                       const organism_touch_t *touch, uint16_t *dst)
{
    int speed = 64 + (int)(audio->level * 72.0f);
    int tx = touch->active ? touch->x / FX_CELL_SIZE : -1000;
    int ty = touch->active ? touch->y / FX_CELL_SIZE : -1000;

    for (int y = 0; y < fx->grid_h; y++) {
        for (int x = 0; x < fx->grid_w; x++) {
            int vx = fx_sin(fx, (uint32_t)(y * 9 + (int)fx->tick * 2)) *
                     speed >> 15;
            int vy = fx_sin(fx, (uint32_t)(x * 7 + y * 3 - (int)fx->tick * 3)) *
                     speed >> 15;
            int dx = x - tx;
            int dy = y - ty;
            int distance_sq = dx * dx + dy * dy;
            if (touch->active && distance_sq < 100) {
                vx += -dy * 320 / (distance_sq + 4);
                vy += dx * 320 / (distance_sq + 4);
            }
            int value = sample_advected(fx, fx->a, (x << 8) - vx,
                                        (y << 8) - vy);
            int neighbors = (field_at(fx, fx->a, x - 1, y) +
                             field_at(fx, fx->a, x + 1, y) +
                             field_at(fx, fx->a, x, y - 1) +
                             field_at(fx, fx->a, x, y + 1)) / 4;
            value = (value * 246 + neighbors * 6) >> 8;
            fx->b[y * fx->grid_w + x] = (int16_t)value;
        }
    }

    int16_t *old = fx->a;
    fx->a = fx->b;
    fx->b = old;

    for (int source = 0; source < 3; source++) {
        uint32_t phase = fx->tick + (uint32_t)source * 71u;
        int sx = (fx_sin(fx, phase) + 32768) * (fx->grid_w - 1) >> 16;
        int sy = (fx_sin(fx, phase * 2u + 43u) + 32768) *
                 (fx->grid_h - 1) >> 16;
        int amount = 12 + (int)(audio->level * 20.0f + audio->bass * 15.0f);
        if (fx->tick == 0) {
            amount *= 4;
        }
        add_light(fx, fx->a, sx, sy, 4 + (int)(audio->mid * 3.0f), amount);
    }
    if (touch->active) {
        add_light(fx, fx->a, tx, ty, 7, 120);
    }
    render_field(fx, fx->a, ORGANISM_VISUAL_INK, 0, 4, dst);
}

static void disturb_water(organism_fx_t *fx, int cx, int cy, int amount)
{
    for (int y = cy - 3; y <= cy + 3; y++) {
        if (y < 0 || y >= fx->grid_h) {
            continue;
        }
        for (int x = cx - 3; x <= cx + 3; x++) {
            if (x < 0 || x >= fx->grid_w) {
                continue;
            }
            int dx = x - cx;
            int dy = y - cy;
            int distance_sq = dx * dx + dy * dy;
            if (distance_sq > 9) {
                continue;
            }
            int index = y * fx->grid_w + x;
            int add = amount * (10 - distance_sq) / 10;
            fx->a[index] = (int16_t)clamp_int(fx->a[index] + add, -2048, 2047);
        }
    }
}

static void render_ripple(organism_fx_t *fx, const organism_touch_t *touch,
                          uint16_t *dst)
{
    if ((fx->tick % 48u) == 0u) {
        int x = (fx_sin(fx, fx->tick / 3u + 19u) + 32768) *
                (fx->grid_w - 1) >> 16;
        int y = (fx_sin(fx, fx->tick / 2u + 87u) + 32768) *
                (fx->grid_h - 1) >> 16;
        disturb_water(fx, x, y, 1500);
    }
    if (touch->active) {
        disturb_water(fx, touch->x / FX_CELL_SIZE, touch->y / FX_CELL_SIZE, 950);
    }

    for (int y = 0; y < fx->grid_h; y++) {
        for (int x = 0; x < fx->grid_w; x++) {
            int index = y * fx->grid_w + x;
            int sum = field_at(fx, fx->a, x - 1, y) +
                      field_at(fx, fx->a, x + 1, y) +
                      field_at(fx, fx->a, x, y - 1) +
                      field_at(fx, fx->a, x, y + 1);
            int value = (sum / 2 - fx->b[index]) * 253 / 256;
            fx->c[index] = (int16_t)clamp_int(value, -2048, 2047);
        }
    }

    int16_t *previous = fx->b;
    fx->b = fx->a;
    fx->a = fx->c;
    fx->c = previous;
    render_field(fx, fx->a, ORGANISM_VISUAL_RIPPLE, 128, 16, dst);
}

typedef struct {
    const organism_fx_t *fx;
    const uint8_t (*colors)[3];
    uint16_t *dst;
} fx_aurora_job_t;

static void aurora_job(void *ctx, int index, int worker)
{
    const fx_aurora_job_t *job = ctx;
    const organism_fx_t *fx = job->fx;
    const uint8_t (*colors)[3] = job->colors;
    const int blocks = (fx->width + FX_BLOCK_SIZE - 1) / FX_BLOCK_SIZE;
    const int32_t *center_of = fx->columns;
    const int32_t *rays_of = fx->columns + 3 * blocks;
    uint16_t *block_colors = fx->blocks[worker];
    int y0;
    const int y1 = job_rows(fx, index, &y0);
    for (int py = y0; py < y1; py += FX_BLOCK_SIZE) {
        int ny = py * 256 / fx->height;
        for (int bx = 0; bx < blocks; bx++) {
            int r = 1;
            int g = 2 + ny / 64;
            int b = 8 + ny / 32;
            for (int layer = 0; layer < 3; layer++) {
                int distance = abs(ny - center_of[layer * blocks + bx]);
                int intensity = 235 - distance * 4;
                if (intensity <= 0) {
                    continue;
                }
                intensity = intensity * rays_of[layer * blocks + bx] / 225;
                r += colors[layer][0] * intensity / 255;
                g += colors[layer][1] * intensity / 255;
                b += colors[layer][2] * intensity / 255;
            }
            block_colors[bx] = rgb565(clamp_int(r, 0, 255), clamp_int(g, 0, 255),
                                      clamp_int(b, 0, 255));
        }
        write_block_row(fx, job->dst, py, worker);
    }
}

static void render_aurora(organism_fx_t *fx, const organism_touch_t *touch,
                          uint16_t *dst)
{
    static const uint8_t colors[3][3] = {
        { 15, 185, 145 }, { 95, 55, 210 }, { 0, 135, 200 },
    };

    /* Every term but the final distance depends only on the column: the
     * band centre (with its warp and the touch pull) and the ray strength
     * per layer are computed once per block column. */
    const int blocks = (fx->width + FX_BLOCK_SIZE - 1) / FX_BLOCK_SIZE;
    int32_t *center_of = fx->columns;           /* [layer * blocks + bx] */
    int32_t *rays_of = fx->columns + 3 * blocks; /* [layer * blocks + bx] */
    for (int bx = 0; bx < blocks; bx++) {
        int px = bx * FX_BLOCK_SIZE;
        int nx = px * 256 / fx->width;
        int warp = (fx_sin(fx, (uint32_t)(nx * 7 - (int)fx->tick * 2)) *
                    fx_sin(fx, (uint32_t)(nx * 3 + (int)fx->tick)) /
                    32768) * 8 / 32767;
        for (int layer = 0; layer < 3; layer++) {
            uint32_t phase = (uint32_t)(nx * (layer + 2) +
                                        (int)fx->tick * (layer + 1));
            int center = 128 + fx_sin(fx, phase) * (22 + layer * 7) / 32768;
            center += fx_sin(fx, phase / 3u + 47u) * 18 / 32768;
            if (touch->active) {
                int influence = 190 - abs(px - touch->x);
                if (influence > 0) {
                    int target = touch->y * 256 / fx->height;
                    center += (target - center) * influence / (190 * 2);
                }
            }
            center_of[layer * blocks + bx] = center + warp;
            rays_of[layer * blocks + bx] =
                165 + fx_sin(fx, (uint32_t)(nx * (11 + layer * 3) +
                                            (int)fx->tick * 2)) / 512;
        }
    }

    fx_aurora_job_t job = { .fx = fx, .colors = colors, .dst = dst };
    organism_parallel_for(&fx->parallel, aurora_job, &job, job_count(fx));
}

static void update_blob(organism_fx_t *fx, fx_blob_t *blob,
                        const organism_touch_t *touch, int index)
{
    blob->vx += fx_sin(fx, fx->tick + (uint32_t)blob->phase) / 2048;
    blob->vy += fx_sin(fx, fx->tick * 2u + (uint32_t)blob->phase + 61u) / 2048;
    if (touch->active) {
        int32_t tx = (touch->x / FX_CELL_SIZE) * 256;
        int32_t ty = (touch->y / FX_CELL_SIZE) * 256;
        blob->vx += (tx - blob->x) / (96 + index * 4);
        blob->vy += (ty - blob->y) / (96 + index * 4);
    }
    blob->vx = blob->vx * 250 / 256;
    blob->vy = blob->vy * 250 / 256;
    blob->vx = clamp_int(blob->vx, -160, 160);
    blob->vy = clamp_int(blob->vy, -160, 160);
    blob->x += blob->vx;
    blob->y += blob->vy;

    int margin_x = (fx->grid_w > 10 ? 5 : 0) << 8;
    int margin_y = (fx->grid_h > 10 ? 5 : 0) << 8;
    int max_x = ((fx->grid_w - 1) << 8) - margin_x;
    int max_y = ((fx->grid_h - 1) << 8) - margin_y;
    if (blob->x < margin_x || blob->x > max_x) {
        blob->x = clamp_int(blob->x, margin_x, max_x);
        blob->vx = -blob->vx;
    }
    if (blob->y < margin_y || blob->y > max_y) {
        blob->y = clamp_int(blob->y, margin_y, max_y);
        blob->vy = -blob->vy;
    }
}

static void render_bloom(organism_fx_t *fx, const organism_audio_t *audio,
                         const organism_touch_t *touch, uint16_t *dst)
{
    for (int i = 0; i < fx->cells; i++) {
        fx->a[i] = (int16_t)(fx->a[i] * 238 / 256);
    }
    for (int i = 0; i < FX_BLOBS; i++) {
        fx_blob_t *blob = &fx->blobs[i];
        update_blob(fx, blob, touch, i);
        int radius = 4 + i % 3 + (int)(audio->bass * 4.0f);
        int amount = 34 + (int)(audio->level * 48.0f);
        add_light(fx, fx->a, (int)(blob->x >> 8), (int)(blob->y >> 8),
                  radius, amount);
    }
    if (touch->active) {
        add_light(fx, fx->a, touch->x / FX_CELL_SIZE, touch->y / FX_CELL_SIZE,
                  8, 110);
    }
    render_field(fx, fx->a, ORGANISM_VISUAL_BLOOM, 0, 4, dst);
}

static void render_spectra(organism_fx_t *fx, const organism_audio_t *audio,
                           const organism_touch_t *touch, uint16_t *dst)
{
    bool silent = true;
    for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
        if (audio->bands[i] > 3u) {
            silent = false;
            break;
        }
    }
    for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
        int target = audio->bands[i];
        if (silent) {
            target = 7 + (fx_sin(fx, fx->tick + (uint32_t)i * 17u) + 32768) / 4096;
        }
        fx->bands[i] = (int16_t)((fx->bands[i] * 3 + target) / 4);
    }

    memmove(fx->a + fx->grid_w, fx->a,
            (size_t)(fx->cells - fx->grid_w) * sizeof(*fx->a));
    for (int x = 0; x < fx->grid_w; x++) {
        int position = x * ORGANISM_AUDIO_BANDS / fx->grid_w;
        int next = position + 1 < ORGANISM_AUDIO_BANDS ? position + 1 : position;
        int fraction = x * ORGANISM_AUDIO_BANDS % fx->grid_w;
        int level = (fx->bands[position] * (fx->grid_w - fraction) +
                     fx->bands[next] * fraction) / fx->grid_w;
        int texture = fx_sin(fx, (uint32_t)(x * 5 + (int)fx->tick * 3)) / 4096;
        fx->a[x] = (int16_t)clamp_int(level + texture * level / 255, 0, 255);
    }
    if (touch->active) {
        add_light(fx, fx->a, touch->x / FX_CELL_SIZE, touch->y / FX_CELL_SIZE,
                  6, 255);
    }
    render_field(fx, fx->a, ORGANISM_VISUAL_SPECTRA, 0, 1, dst);
}

organism_fx_t *organism_fx_create(int width, int height, bool rotate_180,
                                  uint32_t seed, organism_alloc_fn alloc,
                                  organism_free_fn free)
{
    if (width <= 0 || height <= 0 || alloc == NULL || free == NULL) {
        return NULL;
    }
    organism_fx_t *fx = alloc(sizeof(*fx));
    if (fx == NULL) {
        return NULL;
    }
    memset(fx, 0, sizeof(*fx));
    fx->width = width;
    fx->height = height;
    fx->grid_w = (width + FX_CELL_SIZE - 1) / FX_CELL_SIZE;
    fx->grid_h = (height + FX_CELL_SIZE - 1) / FX_CELL_SIZE;
    fx->cells = fx->grid_w * fx->grid_h;
    fx->rotate_180 = rotate_180;
    fx->free_fn = free;
    fx->rng = seed ^ 0xA511E9B3u;

    size_t bytes = (size_t)fx->cells * sizeof(*fx->a);
    fx->a = alloc(bytes);
    fx->b = alloc(bytes);
    fx->c = alloc(bytes);
    const int blocks = (width + FX_BLOCK_SIZE - 1) / FX_BLOCK_SIZE;
    bool scratch_ok = true;
    for (int w = 0; w < ORGANISM_MAX_WORKERS; w++) {
        fx->line[w] = alloc((size_t)width * sizeof(uint16_t));
        fx->blocks[w] = alloc((size_t)blocks * sizeof(uint16_t));
        scratch_ok = scratch_ok && fx->line[w] != NULL && fx->blocks[w] != NULL;
    }
    fx->columns = alloc((size_t)blocks * 6u * sizeof(int32_t));
    if (fx->a == NULL || fx->b == NULL || fx->c == NULL || !scratch_ok ||
        fx->columns == NULL) {
        organism_fx_destroy(fx);
        return NULL;
    }
    for (int i = 0; i < FX_SIN_SIZE; i++) {
        fx->sin_table[i] = (int16_t)lrintf(sinf((float)FX_TWO_PI * i /
                                                FX_SIN_SIZE) * 32767.0f);
    }
    build_palettes(fx);
    organism_fx_reset(fx, ORGANISM_VISUAL_DRIFT);
    return fx;
}

void organism_fx_destroy(organism_fx_t *fx)
{
    if (fx == NULL) {
        return;
    }
    organism_free_fn free_fn = fx->free_fn;
    free_fn(fx->a);
    free_fn(fx->b);
    free_fn(fx->c);
    for (int w = 0; w < ORGANISM_MAX_WORKERS; w++) {
        free_fn(fx->line[w]);
        free_fn(fx->blocks[w]);
    }
    free_fn(fx->columns);
    free_fn(fx);
}

void organism_fx_set_parallel(organism_fx_t *fx,
                              const organism_parallel_t *parallel)
{
    if (fx != NULL) {
        fx->parallel = parallel != NULL ? *parallel : (organism_parallel_t){ 0 };
    }
}

void organism_fx_reset(organism_fx_t *fx, organism_visual_t visual)
{
    if (fx == NULL || visual < 0 || visual >= ORGANISM_VISUAL_COUNT) {
        return;
    }
    size_t bytes = (size_t)fx->cells * sizeof(*fx->a);
    memset(fx->a, 0, bytes);
    memset(fx->b, 0, bytes);
    memset(fx->c, 0, bytes);
    memset(fx->bands, 0, sizeof(fx->bands));
    memset(fx->blobs, 0, sizeof(fx->blobs));
    fx->visual = visual;
    fx->tick = 0;
    fx->rng ^= 0x9E3779B9u ^ (uint32_t)visual * 0x85EBCA6Bu;
    if (fx->rng == 0) {
        fx->rng = 0x6D2B79F5u;
    }
    int range_x = fx->grid_w > 10 ? fx->grid_w - 10 : 1;
    int range_y = fx->grid_h > 10 ? fx->grid_h - 10 : 1;
    for (int i = 0; i < FX_BLOBS; i++) {
        fx_blob_t *blob = &fx->blobs[i];
        int start_x = fx->grid_w > 10 ? 5 : 0;
        int start_y = fx->grid_h > 10 ? 5 : 0;
        blob->x = (int32_t)(start_x + (int)(fx_random(fx) % (uint32_t)range_x)) << 8;
        blob->y = (int32_t)(start_y + (int)(fx_random(fx) % (uint32_t)range_y)) << 8;
        blob->vx = (int32_t)(fx_random(fx) % 121u) - 60;
        blob->vy = (int32_t)(fx_random(fx) % 121u) - 60;
        blob->phase = (uint8_t)(fx_random(fx) & 255u);
    }
}

void organism_fx_render(organism_fx_t *fx, const organism_audio_t *audio,
                        const organism_touch_t *touch, uint16_t *dst)
{
    if (fx == NULL || audio == NULL || touch == NULL || dst == NULL) {
        return;
    }
    switch (fx->visual) {
    case ORGANISM_VISUAL_INK:
        render_ink(fx, audio, touch, dst);
        break;
    case ORGANISM_VISUAL_RIPPLE:
        render_ripple(fx, touch, dst);
        break;
    case ORGANISM_VISUAL_AURORA:
        render_aurora(fx, touch, dst);
        break;
    case ORGANISM_VISUAL_BLOOM:
        render_bloom(fx, audio, touch, dst);
        break;
    case ORGANISM_VISUAL_SPECTRA:
        render_spectra(fx, audio, touch, dst);
        break;
    case ORGANISM_VISUAL_DRIFT:
    case ORGANISM_VISUAL_COUNT:
    default:
        return;
    }
    fx->tick++;
}
