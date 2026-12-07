#include "organism_audio_fx.h"
#include "organism_prof.h"
#include "organism_raster.h"

#include <math.h>
#include <string.h>

#define AFX_HISTORY_COLS 128
#define AFX_HISTORY_ROWS 128
#define AFX_3D_ROWS 64
#define AFX_BLOCK 4
#define AFX_TWO_PI 6.283185307179586476925286766559
/* Rows per band for the banded scenes: dst and src of one band (2 x 64 KB
 * on the panel) stay in the 256 KB L2 cache while lines are drawn. */
#define AFX_BAND_ROWS 16 /* two workers x (dst + src) bands stay in the 256 KB L2 */

typedef struct {
    uint8_t at;
    uint8_t r;
    uint8_t g;
    uint8_t b;
} afx_stop_t;

/* One 3D spectrogram vertex. Coordinates stay far inside int16_t for
 * frames up to the engine's 8192 px limit and any int16_t touch point. */
typedef struct {
    int16_t x;
    int16_t top;
    uint16_t color;
} afx_point_t;

typedef struct {
    int16_t baseline;
    int16_t min_y;
    uint16_t tick_color;
} afx_row_t;

/* Target of the banded line drawing: only rows y0..y1-1 are written. */
typedef struct {
    uint16_t *dst;
    const uint16_t *src;
    const organism_trail_lut_t *prev; /* NULL: plain draw */
    int width;
    int height;
    bool rotate;
    int y0;
    int y1;
} afx_band_t;

struct organism_audio_fx {
    int width;
    int height;
    bool rotate_180;
    organism_free_fn free_fn;
    organism_visual_t visual;
    uint32_t tick;
    uint32_t row_accum;
    uint16_t palette[5][256];
    int16_t sin_table[256];
    uint8_t *spectrogram;
    uint8_t *spectrogram_3d;
    float dominant_smooth;
    float bass_smooth;
    float level_smooth;
    int mode_n_q8;
    int mode_m_q8;
    organism_trail_lut_t trail_prev; /* keep: weight of the previous frame */
    organism_trail_lut_t trail_cur;  /* 100 - keep: weight of the new frame */
    organism_parallel_t parallel;
    /* Scratch per worker (see organism_parallel_t). */
    uint16_t *line[ORGANISM_MAX_WORKERS];   /* one physical row */
    uint16_t *line2[ORGANISM_MAX_WORKERS];  /* a second physical row */
    uint16_t *blocks[ORGANISM_MAX_WORKERS]; /* a color per 4-pixel block */
    int16_t *osc_a;   /* cymatics: per block column terms */
    int16_t *osc_b;
    afx_point_t *points; /* 3D: AFX_3D_ROWS x AFX_HISTORY_COLS */
    /* CYMATIC output is constant per 4x4 block wherever its previous
     * frame was. cym_frame is the last frame it wrote and cym_rows[by]
     * says block row by of it still is (overlay rows are reported via
     * organism_audio_fx_mark_overlay); there a block row's trail input is
     * one pixel per block instead of every pixel. */
    const uint16_t *cym_frame;
    uint8_t *cym_rows;
    uint8_t *cym_rows_next;
    afx_row_t rows_3d[AFX_3D_ROWS];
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

static uint16_t rgb565(int r, int g, int b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void build_gradient(uint16_t *palette, const afx_stop_t *stops,
                           int count)
{
    int segment = 0;
    for (int i = 0; i < 256; i++) {
        while (segment + 2 < count && i > stops[segment + 1].at) {
            segment++;
        }
        const afx_stop_t *a = &stops[segment];
        const afx_stop_t *b = &stops[segment + 1];
        int span = b->at - a->at;
        int offset = clamp_int(i - a->at, 0, span > 0 ? span : 1);
        int divisor = span > 0 ? span : 1;
        palette[i] = rgb565(a->r + (b->r - a->r) * offset / divisor,
                            a->g + (b->g - a->g) * offset / divisor,
                            a->b + (b->b - a->b) * offset / divisor);
    }
}

static void build_palettes(organism_audio_fx_t *fx)
{
    static const afx_stop_t spectrogram[] = {
        { 0, 0, 0, 0 }, { 48, 4, 10, 48 }, { 104, 10, 85, 160 },
        { 164, 235, 50, 130 }, { 218, 255, 185, 45 }, { 255, 255, 255, 230 },
    };
    static const afx_stop_t spatial[] = {
        { 0, 0, 0, 0 }, { 48, 3, 12, 35 }, { 104, 0, 80, 150 },
        { 164, 0, 210, 190 }, { 218, 220, 80, 220 }, { 255, 255, 235, 235 },
    };
    static const afx_stop_t sand[] = {
        { 0, 0, 0, 0 }, { 48, 35, 15, 8 }, { 104, 115, 55, 18 },
        { 164, 210, 135, 45 }, { 218, 255, 220, 130 }, { 255, 255, 255, 245 },
    };
    build_gradient(fx->palette[0], spectrogram, 6);
    build_gradient(fx->palette[1], spatial, 6);
    build_gradient(fx->palette[2], spatial, 6);
    build_gradient(fx->palette[3], spectrogram, 6);
    build_gradient(fx->palette[4], sand, 6);
}

static int afx_sin(const organism_audio_fx_t *fx, int phase)
{
    return fx->sin_table[(unsigned)phase & 255u];
}

static void put_pixel(const organism_audio_fx_t *fx, uint16_t *dst,
                      int x, int y, uint16_t color)
{
    if (x < 0 || x >= fx->width || y < 0 || y >= fx->height) {
        return;
    }
    if (fx->rotate_180) {
        x = fx->width - 1 - x;
        y = fx->height - 1 - y;
    }
    dst[(size_t)y * fx->width + x] = color;
}

static void fill_block(const organism_audio_fx_t *fx, uint16_t *dst,
                       int x, int y, int w, int h, uint16_t color)
{
    int x0 = clamp_int(x, 0, fx->width);
    int y0 = clamp_int(y, 0, fx->height);
    int x1 = clamp_int(x + w, 0, fx->width);
    int y1 = clamp_int(y + h, 0, fx->height);
    for (int row = y0; row < y1; row++) {
        int py = fx->rotate_180 ? fx->height - 1 - row : row;
        uint16_t *out = dst + (size_t)py * fx->width;
        for (int col = x0; col < x1; col++) {
            int px = fx->rotate_180 ? fx->width - 1 - col : col;
            out[px] = color;
        }
    }
}

static void draw_line(const organism_audio_fx_t *fx, uint16_t *dst,
                      int x0, int y0, int x1, int y1, uint16_t color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;) {
        put_pixel(fx, dst, x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
        }
    }
}

static void draw_grid(const organism_audio_fx_t *fx, uint16_t *dst,
                      uint16_t color)
{
    int step_x = fx->width / 8 > 0 ? fx->width / 8 : 1;
    int step_y = fx->height / 6 > 0 ? fx->height / 6 : 1;
    for (int x = 0; x < fx->width; x += step_x) {
        for (int y = 0; y < fx->height; y += 4) {
            put_pixel(fx, dst, x, y, color);
        }
    }
    for (int y = 0; y < fx->height; y += step_y) {
        for (int x = 0; x < fx->width; x += 4) {
            put_pixel(fx, dst, x, y, color);
        }
    }
}

/* Rows y0..y1-1 of job index (AFX_BAND_ROWS each); returns the row count. */
static int band_rows(const organism_audio_fx_t *fx, int index, int *y0)
{
    *y0 = index * AFX_BAND_ROWS;
    const int left = fx->height - *y0;
    return left < AFX_BAND_ROWS ? left : AFX_BAND_ROWS;
}

static int band_count(const organism_audio_fx_t *fx)
{
    return (fx->height + AFX_BAND_ROWS - 1) / AFX_BAND_ROWS;
}

typedef struct {
    organism_audio_fx_t *fx;
    uint16_t *dst;
    const uint16_t *src;
} afx_trail_job_t;

static void trail_job(void *ctx, int index, int worker)
{
    (void)worker;
    const afx_trail_job_t *job = ctx;
    int y0;
    const int rows = band_rows(job->fx, index, &y0);
    /* Pixel-wise, so physical rows serve as well as logical ones. */
    const size_t offset = (size_t)y0 * job->fx->width;
    organism_trail_scale_run(job->dst + offset, job->src + offset,
                             (size_t)rows * job->fx->width,
                             &job->fx->trail_prev);
}

static void begin_frame(organism_audio_fx_t *fx, uint16_t *dst,
                        const uint16_t *src, int trail)
{
    ORGANISM_PROF_BEGIN(prof_start);
    if (src == NULL || trail <= 0) {
        memset(dst, 0, (size_t)fx->width * fx->height * sizeof(uint16_t));
        ORGANISM_PROF_END(prof_start, ORGANISM_PROF_TRAIL);
        return;
    }
    /* Each channel keeps floor(c * keep / 100). */
    organism_trail_lut_set(&fx->trail_prev, trail);
    afx_trail_job_t job = { .fx = fx, .dst = dst, .src = src };
    organism_parallel_for(&fx->parallel, trail_job, &job, band_count(fx));
    ORGANISM_PROF_END(prof_start, ORGANISM_PROF_TRAIL);
}

static int spectrum_value(const organism_audio_t *audio, int column)
{
    int index = column * ORGANISM_SPECTRUM_BINS / AFX_HISTORY_COLS;
    index = clamp_int(index, 0, ORGANISM_SPECTRUM_BINS - 1);
    return audio->spectrum[index];
}

static void scroll_rows(organism_audio_fx_t *fx, uint8_t *history,
                        int columns, int rows, uint32_t advance,
                        const organism_audio_t *audio,
                        const organism_touch_t *touch)
{
    if (advance == 0) {
        return;
    }
    if (advance >= (uint32_t)rows) {
        memset(history, 0, (size_t)columns * rows);
        advance = rows;
    } else {
        memmove(history + (size_t)advance * columns, history,
                (size_t)(rows - advance) * columns);
        memset(history, 0, (size_t)advance * columns);
    }
    int touch_col = touch->active
                        ? touch->x * columns / (fx->width > 0 ? fx->width : 1)
                        : -1;
    for (uint32_t row = 0; row < advance; row++) {
        for (int col = 0; col < columns; col++) {
            int value = spectrum_value(audio, col);
            if (touch_col >= 0) {
                int distance = col - touch_col;
                if (distance >= -4 && distance <= 4) {
                    value += (5 - (distance < 0 ? -distance : distance)) * 16;
                }
            }
            history[(size_t)row * columns + col] =
                (uint8_t)clamp_int(value, 0, 255);
        }
    }
}

static void render_oscillogram(organism_audio_fx_t *fx,
                               const organism_audio_t *audio,
                               const organism_touch_t *touch,
                               const organism_params_t *params,
                               uint16_t *dst, const uint16_t *src)
{
    begin_frame(fx, dst, src, params->trail / 2);
    draw_grid(fx, dst, 0x10A2u);
    int zoom = 100;
    if (touch->active && fx->height > 0) {
        zoom = 60 + clamp_int(touch->y, 0, fx->height - 1) * 240 /
                           fx->height;
    }
    int count = audio->wave_count;
    if (count < 2) {
        draw_line(fx, dst, 0, fx->height / 3, fx->width - 1, fx->height / 3,
                  0x2D7Fu);
        draw_line(fx, dst, 0, fx->height * 2 / 3, fx->width - 1,
                  fx->height * 2 / 3, 0xE2B5u);
        return;
    }
    int center_l = fx->height * 30 / 100;
    int center_r = fx->height * 70 / 100;
    int amplitude = fx->height * 25 / 100;
    int previous_x = 0;
    int previous_l = center_l;
    int previous_r = center_r;
    for (int i = 0; i < count; i++) {
        int x = (count > 1) ? i * (fx->width - 1) / (count - 1) : 0;
        int left = center_l - audio->wave_l[i] * amplitude * zoom /
                                  (32768 * 100);
        int right = center_r - audio->wave_r[i] * amplitude * zoom /
                                   (32768 * 100);
        if (i > 0) {
            draw_line(fx, dst, previous_x, previous_l, x, left, 0x2D7Fu);
            draw_line(fx, dst, previous_x, previous_r, x, right, 0xEB3Cu);
        }
        put_pixel(fx, dst, x, left, 0x7FFFu);
        put_pixel(fx, dst, x, right, 0xFE7Fu);
        previous_x = x;
        previous_l = left;
        previous_r = right;
    }
    if (touch->active) {
        int x = clamp_int(touch->x, 0, fx->width - 1);
        for (int y = 0; y < fx->height; y += 3) {
            put_pixel(fx, dst, x, y, 0xFFFFu);
        }
    }
}

typedef struct {
    organism_audio_fx_t *fx;
    const organism_params_t *params;
    const organism_touch_t *touch;
    uint16_t *dst;
    const uint16_t *src;
    int horizon;   /* 3D */
    bool trail;    /* 3D, cymatics */
    const uint8_t *src_blocks; /* cymatics: block rows of src known constant */
    int phase;     /* cymatics */
    int sharpness;
    int level_gain;
    int bass_lift;
} afx_job_t;

/* One 4x4 block per history cell sample, written a block row at a time;
 * the dotted grid (every 8th row) goes into a copy of the line. */
static void spectrogram_job(void *ctx, int index, int worker)
{
    const afx_job_t *job = ctx;
    const organism_audio_fx_t *fx = job->fx;
    const int width = fx->width;
    const int height = fx->height;
    const int blocks = (width + AFX_BLOCK - 1) / AFX_BLOCK;
    const size_t row_bytes = (size_t)width * sizeof(uint16_t);
    uint16_t *block_colors = fx->blocks[worker];
    uint16_t *line_buf = fx->line[worker];
    uint16_t *grid_buf = fx->line2[worker];
    int y0;
    const int band = band_rows(fx, index, &y0);
    for (int py = y0; py < y0 + band; py += AFX_BLOCK) {
        int row = clamp_int(py * AFX_HISTORY_ROWS / height, 0,
                            AFX_HISTORY_ROWS - 1);
        const uint8_t *history = &fx->spectrogram[row * AFX_HISTORY_COLS];
        int age = row * 55 / (AFX_HISTORY_ROWS - 1);
        int fade = 100 - age * (100 - job->params->trail) / 100;
        for (int bx = 0; bx < blocks; bx++) {
            int col = clamp_int(bx * AFX_BLOCK * AFX_HISTORY_COLS / width, 0,
                                AFX_HISTORY_COLS - 1);
            int value = history[col] * fade / 100;
            block_colors[bx] = fx->palette[0][clamp_int(value, 0, 255)];
        }
        organism_expand_blocks(line_buf, block_colors, width, fx->rotate_180);
        const int rows = height - py < AFX_BLOCK ? height - py : AFX_BLOCK;
        for (int r = 0; r < rows; r++) {
            const int y = py + r;
            const uint16_t *line = line_buf;
            if (y % 8 == 0) {
                memcpy(grid_buf, line_buf, row_bytes);
                for (int col = 0; col <= 8; col++) {
                    int x = col * (width - 1) / 8;
                    grid_buf[fx->rotate_180 ? width - 1 - x : x] = 0x2104u;
                }
                line = grid_buf;
            }
            memcpy(organism_phys_row(job->dst, width, height, fx->rotate_180, y),
                   line, row_bytes);
        }
    }
}

static void render_spectrogram(organism_audio_fx_t *fx,
                               const organism_audio_t *audio,
                               const organism_touch_t *touch,
                               const organism_params_t *params,
                               uint16_t *dst, const uint16_t *src)
{
    (void)src;
    fx->row_accum += (uint32_t)params->speed * 2u;
    uint32_t advance = fx->row_accum / 100u;
    fx->row_accum -= advance * 100u;
    scroll_rows(fx, fx->spectrogram, AFX_HISTORY_COLS, AFX_HISTORY_ROWS,
                advance, audio, touch);

    afx_job_t job = { .fx = fx, .params = params, .dst = dst };
    organism_parallel_for(&fx->parallel, spectrogram_job, &job, band_count(fx));
}

static inline void band_plot(const afx_band_t *band, int x, int y,
                             uint16_t color)
{
    if ((unsigned)x >= (unsigned)band->width || y < band->y0 || y >= band->y1) {
        return;
    }
    const size_t index =
        band->rotate ? (size_t)(band->height - 1 - y) * band->width +
                           (size_t)(band->width - 1 - x)
                     : (size_t)y * band->width + (size_t)x;
    /* With a trail, color is pre-scaled and the previous frame shows
     * through exactly as the full-frame trail pass would blend it. */
    band->dst[index] = band->prev != NULL
                           ? (uint16_t)(color + organism_trail_scale(band->prev,
                                                                     band->src[index]))
                           : color;
}

/* draw_line() restricted to the band's rows: same pixels, same order. */
static void band_line(const afx_band_t *band, int x0, int y0, int x1, int y1,
                      uint16_t color)
{
    const int low = y0 < y1 ? y0 : y1;
    const int high = y0 < y1 ? y1 : y0;
    if (high < band->y0 || low >= band->y1) {
        return;
    }
    if (x0 == x1) {
        const int from = low > band->y0 ? low : band->y0;
        const int to = high < band->y1 - 1 ? high : band->y1 - 1;
        for (int y = from; y <= to; y++) {
            band_plot(band, x0, y, color);
        }
        return;
    }
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    if (dx <= -dy) {
        /* Steep: jump straight to the band's first row. */
        const int skip = sy > 0 ? band->y0 - y0 : y0 - (band->y1 - 1);
        if (skip > 0) {
            organism_line_advance_steep(x0, y0, x1, y1, skip, &x0, &y0, &error);
        }
    }
    for (;;) {
        band_plot(band, x0, y0, color);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int twice = 2 * error;
        if (twice >= dy) {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx) {
            error += dx;
            y0 += sy;
            /* y only moves one way: past the band, nothing is left. */
            if (sy > 0 ? y0 >= band->y1 : y0 < band->y0) {
                break;
            }
        }
    }
}

/*
 * One band: the background (sky gradient over the previous frame's trail)
 * and every line clipped to the band, in the original drawing order, while
 * the band is cache resident. Each line pixel is blended with the previous
 * frame where it lands, which is what the full-frame trail pass after
 * drawing produced.
 */
static void spectrogram_3d_job(void *ctx, int index, int worker)
{
    (void)worker;
    const afx_job_t *job = ctx;
    const organism_audio_fx_t *fx = job->fx;
    const int width = fx->width;
    const int height = fx->height;
    const int horizon = job->horizon;
    const bool trail = job->trail;
    int y0;
    const int rows = band_rows(fx, index, &y0);
    const afx_band_t band = {
        .dst = job->dst,
        .src = job->src,
        .prev = trail ? &fx->trail_prev : NULL,
        .width = width,
        .height = height,
        .rotate = fx->rotate_180,
        .y0 = y0,
        .y1 = y0 + rows,
    };
    /* Bench: background time of worker 0 (the whole frame on one core). */
    ORGANISM_PROF_BEGIN(prof_background);
    for (int y = band.y0; y < band.y1; y++) {
        uint16_t sky = 0;
        int block_y = y - y % AFX_BLOCK;
        if (block_y < horizon) {
            int shade = 3 + block_y * 10 / (horizon > 0 ? horizon : 1);
            sky = rgb565(1, shade / 2, shade);
        }
        uint16_t *out = organism_phys_row(job->dst, width, height,
                                          fx->rotate_180, y);
        if (!trail) {
            organism_fill_run(out, sky, (size_t)width);
            continue;
        }
        const uint16_t *in = organism_phys_row_const(job->src, width, height,
                                                     fx->rotate_180, y);
        if (sky == 0) {
            organism_trail_scale_run(out, in, (size_t)width, &fx->trail_prev);
        } else {
            organism_trail_blend_const_run(
                out, in, organism_trail_scale(&fx->trail_cur, sky),
                (size_t)width, &fx->trail_prev);
        }
    }

    if (worker == 0) {
        ORGANISM_PROF_END(prof_background, ORGANISM_PROF_TRAIL);
    }

    const uint16_t line_color = trail ? organism_trail_scale(&fx->trail_cur, 0x18C3u)
                                      : 0x18C3u;
    band_line(&band, 0, horizon, width - 1, horizon, line_color);
    for (int row = AFX_3D_ROWS - 1; row >= 0; row--) {
        const afx_row_t *info = &fx->rows_3d[row];
        if (info->baseline < band.y0 || info->min_y >= band.y1) {
            continue;
        }
        const afx_point_t *points = &fx->points[row * AFX_HISTORY_COLS];
        const uint16_t tick = trail ? organism_trail_scale(&fx->trail_cur,
                                                           info->tick_color)
                                    : info->tick_color;
        for (int col = 0; col < AFX_HISTORY_COLS; col++) {
            if (col > 0) {
                const uint16_t color =
                    trail ? organism_trail_scale(&fx->trail_cur, points[col].color)
                          : points[col].color;
                band_line(&band, points[col - 1].x, points[col - 1].top,
                          points[col].x, points[col].top, color);
            }
            if (col % 16 == 0) {
                band_line(&band, points[col].x, info->baseline,
                          points[col].x, points[col].top, tick);
            }
        }
    }
}

static void render_spectrogram_3d(organism_audio_fx_t *fx,
                                  const organism_audio_t *audio,
                                  const organism_touch_t *touch,
                                  const organism_params_t *params,
                                  uint16_t *dst, const uint16_t *src)
{
    fx->row_accum += (uint32_t)params->speed + 50u;
    uint32_t advance = fx->row_accum / 100u;
    fx->row_accum -= advance * 100u;
    scroll_rows(fx, fx->spectrogram_3d, AFX_HISTORY_COLS, AFX_3D_ROWS,
                advance, audio, touch);

    const int width = fx->width;
    const int height = fx->height;
    const int horizon = height * 24 / 100;

    /* Geometry first (same integer math as drawing it directly). */
    int yaw = touch->active ? (touch->x - width / 2) / 2 : 0;
    int tilt = touch->active ? (touch->y - height / 2) / 5 : 0;
    const int amplitude = 3 + (height - horizon) * 34 / 100;
    for (int row = AFX_3D_ROWS - 1; row >= 0; row--) {
        int depth = AFX_3D_ROWS - 1 - row; /* 0 far, 63 near */
        int row_width = width * (15 + depth * 85 / (AFX_3D_ROWS - 1)) / 100;
        int left = (width - row_width) / 2 + yaw * (AFX_3D_ROWS - row) /
                                                 AFX_3D_ROWS;
        int baseline = horizon +
                       (height - horizon - 28) * depth / (AFX_3D_ROWS - 1) +
                       tilt * depth / (AFX_3D_ROWS - 1);
        int min_y = baseline;
        afx_point_t *points = &fx->points[row * AFX_HISTORY_COLS];
        for (int col = 0; col < AFX_HISTORY_COLS; col++) {
            int value = fx->spectrogram_3d[row * AFX_HISTORY_COLS + col];
            int top = baseline - value * amplitude / 255;
            points[col].x = (int16_t)(left + col * (row_width - 1) /
                                                 (AFX_HISTORY_COLS - 1));
            points[col].top = (int16_t)top;
            points[col].color = fx->palette[1]
                [clamp_int(30 + value * 3 / 4 + depth * 70 / 128, 0, 255)];
            if (top < min_y) {
                min_y = top;
            }
        }
        fx->rows_3d[row].baseline = (int16_t)baseline;
        fx->rows_3d[row].min_y = (int16_t)min_y;
        fx->rows_3d[row].tick_color = fx->palette[1][35 + depth / 2];
    }

    /* Then band by band (spectrogram_3d_job). */
    const int keep = params->trail / 2;
    const bool trail = src != NULL && keep > 0;
    if (trail) {
        organism_trail_lut_set(&fx->trail_prev, keep);
        organism_trail_lut_set(&fx->trail_cur, 100 - keep);
    }
    afx_job_t job = {
        .fx = fx,
        .dst = dst,
        .src = src,
        .horizon = horizon,
        .trail = trail,
    };
    organism_parallel_for(&fx->parallel, spectrogram_3d_job, &job,
                          band_count(fx));
}

static void render_vectorscope(organism_audio_fx_t *fx,
                               const organism_audio_t *audio,
                               const organism_touch_t *touch,
                               const organism_params_t *params,
                               uint16_t *dst, const uint16_t *src)
{
    begin_frame(fx, dst, src, params->trail);
    int cx = fx->width / 2;
    int cy = fx->height / 2;
    draw_grid(fx, dst, 0x10A2u);
    for (int angle = 0; angle < 8; angle++) {
        int dx = afx_sin(fx, angle * 32 + 64) * fx->width / 32768 / 3;
        int dy = afx_sin(fx, angle * 32) * fx->height / 32768 / 3;
        put_pixel(fx, dst, cx + dx, cy + dy, 0x18E3u);
        put_pixel(fx, dst, cx - dx, cy - dy, 0x18E3u);
    }
    draw_line(fx, dst, 0, cy, fx->width - 1, cy, 0x18E3u);
    draw_line(fx, dst, cx, 0, cx, fx->height - 1, 0x18E3u);

    int count = audio->wave_count;
    if (count < 2) {
        fill_block(fx, dst, cx - 2, cy - 2, 5, 5, 0x7FFFu);
        return;
    }
    int rotation = touch->active ? touch->x * 256 / fx->width : 0;
    int cos_r = afx_sin(fx, rotation + 64);
    int sin_r = afx_sin(fx, rotation);
    int radius = touch->active ? 46 : 38;
    int amplitude = (fx->width < fx->height ? fx->width : fx->height) *
                    radius / 100;
    int64_t cross = 0;
    int64_t power = 0;
    int stride = 1 + count / 256;
    int previous_x = cx;
    int previous_y = cy;
    for (int i = 0; i < count; i += stride) {
        int32_t l = audio->wave_l[i];
        int32_t r = audio->wave_r[i];
        int32_t x = (l * cos_r - r * sin_r) / 32768;
        int32_t y = (l * sin_r + r * cos_r) / 32768;
        int px = cx + x * amplitude / 32768;
        int py = cy - y * amplitude / 32768;
        if (i != 0) {
            draw_line(fx, dst, previous_x, previous_y, px, py, 0x4D7Fu);
        }
        fill_block(fx, dst, px - 1, py - 1, 3, 3, 0x8FFFu);
        previous_x = px;
        previous_y = py;
        cross += (int64_t)audio->wave_l[i] * audio->wave_r[i];
        power += (int64_t)audio->wave_l[i] * audio->wave_l[i] +
                 (int64_t)audio->wave_r[i] * audio->wave_r[i];
    }
    int correlation = power > 0 ? (int)(cross * 100 / power) : 0;
    uint16_t center = correlation > 20
                          ? 0x07FFu
                          : (correlation < -20 ? 0xF81Fu : 0xFFFFu);
    fill_block(fx, dst, cx - 3, cy - 3, 7, 7, center);
}

static uint16_t sand_palette(const organism_audio_fx_t *fx, int value)
{
    return fx->palette[4][clamp_int(value, 0, 255)];
}

static int dominant_mode(float hz, int *n, int *m)
{
    static const int edges[] = {
        55, 82, 110, 165, 220, 330, 440, 660,
        880, 1320, 1760, 2640, 3520, 5280, 7040,
    };
    int index = 0;
    while (index < 14 && hz >= (float)edges[index]) {
        index++;
    }
    *n = 2 + index % 5;
    *m = 3 + (index / 5 + index % 3) % 5;
    if (*m == *n) {
        *m = 1 + (*m + 1) % 7;
    }
    return index;
}

static void cymatics_job(void *ctx, int index, int worker)
{
    const afx_job_t *job = ctx;
    const organism_audio_fx_t *fx = job->fx;
    const organism_touch_t *touch = job->touch;
    const int width = fx->width;
    const int height = fx->height;
    const int blocks = (width + AFX_BLOCK - 1) / AFX_BLOCK;
    const size_t row_bytes = (size_t)width * sizeof(uint16_t);
    const int phase = job->phase;
    const bool trail = job->trail;
    uint16_t *block_colors = fx->blocks[worker];
    uint16_t *line = fx->line[worker];
    int y0;
    const int band = band_rows(fx, index, &y0);
    for (int y = y0; y < y0 + band; y += AFX_BLOCK) {
        int ny = y * 512 / height;
        int osc_ny = afx_sin(fx, ny * fx->mode_m_q8 / 256 - phase);
        int osc_my = afx_sin(fx, ny * fx->mode_n_q8 / 256 - phase / 2);
        for (int bx = 0; bx < blocks; bx++) {
            int x = bx * AFX_BLOCK;
            int pattern = (fx->osc_a[bx] * osc_ny / 32768 +
                           fx->osc_b[bx] * osc_my / 32768) / 2;
            pattern = pattern < 0 ? -pattern : pattern;
            int value = 255 - pattern * job->sharpness / 32768;
            value = value * job->level_gain / 225;
            value += job->bass_lift;
            if (touch->active) {
                int dx = x - touch->x;
                int dy = y - touch->y;
                int distance = dx * dx + dy * dy;
                if (distance < 220 * 220) {
                    value += (220 * 220 - distance) / (220 * 6);
                }
            }
            uint16_t color = sand_palette(fx, value);
            /* With a trail the block color is pre-scaled by 100 - keep. */
            block_colors[bx] = trail ? organism_trail_scale(&fx->trail_cur, color)
                                     : color;
        }
        const int by = y / AFX_BLOCK;
        const bool src_constant = trail && job->src_blocks != NULL &&
                                  job->src_blocks[by] != 0u;
        if (src_constant) {
            /* Every pixel of a block has the same previous colour: blend
             * per block (the same sum the per-pixel blend makes). */
            const uint16_t *in = organism_phys_row_const(
                job->src, width, height, fx->rotate_180, y);
            for (int bx = 0; bx < blocks; bx++) {
                const int x = bx * AFX_BLOCK;
                const uint16_t before = in[fx->rotate_180 ? width - 1 - x : x];
                block_colors[bx] = (uint16_t)(block_colors[bx] +
                                              organism_trail_scale(&fx->trail_prev,
                                                                   before));
            }
        }
        organism_expand_blocks(line, block_colors, width, fx->rotate_180);
        const int rows = height - y < AFX_BLOCK ? height - y : AFX_BLOCK;
        for (int r = 0; r < rows; r++) {
            uint16_t *out = organism_phys_row(job->dst, width, height,
                                              fx->rotate_180, y + r);
            if (trail && !src_constant) {
                organism_trail_blend_run(
                    out,
                    organism_phys_row_const(job->src, width, height,
                                            fx->rotate_180, y + r),
                    line, (size_t)width, &fx->trail_prev);
            } else {
                memcpy(out, line, row_bytes);
            }
        }
        /* Constant per block unless an unknown previous frame showed
         * through the trail. */
        fx->cym_rows_next[by] = (uint8_t)(!trail || src_constant);
    }
}

static void render_cymatics(organism_audio_fx_t *fx,
                            const organism_audio_t *audio,
                            const organism_touch_t *touch,
                            const organism_params_t *params,
                            uint16_t *dst, const uint16_t *src)
{
    int target_n;
    int target_m;
    float hz = audio->dominant_hz;
    if (hz < 40.0f) {
        hz = 110.0f;
    }
    dominant_mode(hz, &target_n, &target_m);
    fx->mode_n_q8 += (target_n * 256 - fx->mode_n_q8) / 12;
    fx->mode_m_q8 += (target_m * 256 - fx->mode_m_q8) / 12;
    fx->dominant_smooth += (hz - fx->dominant_smooth) * 0.12f;
    fx->bass_smooth += (audio->bass - fx->bass_smooth) * 0.25f;
    fx->level_smooth += (audio->level - fx->level_smooth) * 0.2f;

    int phase = (int)(fx->tick * (uint32_t)(8 + params->speed / 8));
    const int width = fx->width;
    const int blocks = (width + AFX_BLOCK - 1) / AFX_BLOCK;
    /* The pattern is a sum of x-only and y-only waves: tabulate the x terms
     * once per frame, the y terms once per block row. Per-frame constants
     * are hoisted with identical arithmetic. */
    for (int bx = 0; bx < blocks; bx++) {
        int nx = bx * AFX_BLOCK * 512 / width;
        fx->osc_a[bx] = (int16_t)afx_sin(fx, nx * fx->mode_n_q8 / 256 + phase);
        fx->osc_b[bx] = (int16_t)afx_sin(fx, nx * fx->mode_m_q8 / 256 + phase / 2);
    }
    const int sharpness = 225 + (int)(fx->dominant_smooth / 352.0f);
    const int level_gain = 45 + (int)(fx->level_smooth * 180.0f);
    const int bass_lift = (int)(fx->bass_smooth * 28.0f);
    const int keep = params->trail / 3;
    const bool trail = src != NULL && keep > 0;
    if (trail) {
        organism_trail_lut_set(&fx->trail_prev, keep);
        organism_trail_lut_set(&fx->trail_cur, 100 - keep);
    }
    afx_job_t job = {
        .fx = fx,
        .touch = touch,
        .dst = dst,
        .src = src,
        .trail = trail,
        .src_blocks = src != NULL && src == fx->cym_frame ? fx->cym_rows : NULL,
        .phase = phase,
        .sharpness = sharpness,
        .level_gain = level_gain,
        .bass_lift = bass_lift,
    };
    organism_parallel_for(&fx->parallel, cymatics_job, &job, band_count(fx));
    uint8_t *rows = fx->cym_rows;
    fx->cym_rows = fx->cym_rows_next;
    fx->cym_rows_next = rows;
    fx->cym_frame = dst;
}

organism_audio_fx_t *organism_audio_fx_create(int width, int height,
                                              bool rotate_180,
                                              organism_alloc_fn alloc,
                                              organism_free_fn free)
{
    if (width <= 0 || height <= 0 || alloc == NULL || free == NULL) {
        return NULL;
    }
    organism_audio_fx_t *fx = alloc(sizeof(*fx));
    if (fx == NULL) {
        return NULL;
    }
    memset(fx, 0, sizeof(*fx));
    fx->width = width;
    fx->height = height;
    fx->rotate_180 = rotate_180;
    fx->free_fn = free;
    fx->spectrogram = alloc(AFX_HISTORY_COLS * AFX_HISTORY_ROWS);
    fx->spectrogram_3d = alloc(AFX_HISTORY_COLS * AFX_3D_ROWS);
    const int blocks = (width + AFX_BLOCK - 1) / AFX_BLOCK;
    bool scratch_ok = true;
    for (int w = 0; w < ORGANISM_MAX_WORKERS; w++) {
        fx->line[w] = alloc((size_t)width * sizeof(uint16_t));
        fx->line2[w] = alloc((size_t)width * sizeof(uint16_t));
        fx->blocks[w] = alloc((size_t)blocks * sizeof(uint16_t));
        scratch_ok = scratch_ok && fx->line[w] != NULL &&
                     fx->line2[w] != NULL && fx->blocks[w] != NULL;
    }
    fx->osc_a = alloc((size_t)blocks * sizeof(int16_t));
    fx->osc_b = alloc((size_t)blocks * sizeof(int16_t));
    fx->points = alloc((size_t)AFX_3D_ROWS * AFX_HISTORY_COLS * sizeof(afx_point_t));
    const size_t block_rows = (size_t)(height + AFX_BLOCK - 1) / AFX_BLOCK;
    fx->cym_rows = alloc(block_rows);
    fx->cym_rows_next = alloc(block_rows);
    if (fx->spectrogram == NULL || fx->spectrogram_3d == NULL ||
        !scratch_ok ||
        fx->osc_a == NULL || fx->osc_b == NULL || fx->points == NULL ||
        fx->cym_rows == NULL || fx->cym_rows_next == NULL) {
        organism_audio_fx_destroy(fx);
        return NULL;
    }
    for (int i = 0; i < 256; i++) {
        fx->sin_table[i] = (int16_t)lrintf(sinf((float)AFX_TWO_PI * i / 256.0f) *
                                           32767.0f);
    }
    build_palettes(fx);
    organism_trail_lut_init(&fx->trail_prev);
    organism_trail_lut_init(&fx->trail_cur);
    fx->mode_n_q8 = 2 * 256;
    fx->mode_m_q8 = 3 * 256;
    return fx;
}

void organism_audio_fx_destroy(organism_audio_fx_t *fx)
{
    if (fx == NULL) {
        return;
    }
    organism_free_fn free_fn = fx->free_fn;
    free_fn(fx->spectrogram);
    free_fn(fx->spectrogram_3d);
    for (int w = 0; w < ORGANISM_MAX_WORKERS; w++) {
        free_fn(fx->line[w]);
        free_fn(fx->line2[w]);
        free_fn(fx->blocks[w]);
    }
    free_fn(fx->osc_a);
    free_fn(fx->osc_b);
    free_fn(fx->points);
    free_fn(fx->cym_rows);
    free_fn(fx->cym_rows_next);
    free_fn(fx);
}

void organism_audio_fx_set_parallel(organism_audio_fx_t *fx,
                                    const organism_parallel_t *parallel)
{
    if (fx != NULL) {
        fx->parallel = parallel != NULL ? *parallel : (organism_parallel_t){ 0 };
    }
}

void organism_audio_fx_reset(organism_audio_fx_t *fx, organism_visual_t visual)
{
    if (fx == NULL) {
        return;
    }
    memset(fx->spectrogram, 0, AFX_HISTORY_COLS * AFX_HISTORY_ROWS);
    memset(fx->spectrogram_3d, 0, AFX_HISTORY_COLS * AFX_3D_ROWS);
    fx->visual = visual;
    fx->tick = 0;
    fx->row_accum = 0;
    fx->dominant_smooth = 110.0f;
    fx->bass_smooth = 0.0f;
    fx->level_smooth = 0.0f;
    fx->mode_n_q8 = 2 * 256;
    fx->mode_m_q8 = 3 * 256;
    fx->cym_frame = NULL;
}

void organism_audio_fx_mark_overlay(organism_audio_fx_t *fx,
                                    const uint16_t *frame, int y0, int y1)
{
    if (fx == NULL || frame == NULL || frame != fx->cym_frame) {
        return;
    }
    y0 = clamp_int(y0, 0, fx->height);
    y1 = clamp_int(y1, 0, fx->height);
    for (int by = y0 / AFX_BLOCK; by * AFX_BLOCK < y1; by++) {
        fx->cym_rows[by] = 0u;
    }
}

void organism_audio_fx_render(organism_audio_fx_t *fx,
                              const organism_audio_t *audio,
                              const organism_touch_t *touch,
                              const organism_params_t *params,
                              uint16_t *dst, const uint16_t *src)
{
    if (fx == NULL || audio == NULL || touch == NULL || params == NULL ||
        dst == NULL) {
        return;
    }
    switch (fx->visual) {
    case ORGANISM_VISUAL_OSCILLOGRAM:
        render_oscillogram(fx, audio, touch, params, dst, src);
        break;
    case ORGANISM_VISUAL_SPECTROGRAM:
        render_spectrogram(fx, audio, touch, params, dst, src);
        break;
    case ORGANISM_VISUAL_SPECTROGRAM_3D:
        render_spectrogram_3d(fx, audio, touch, params, dst, src);
        break;
    case ORGANISM_VISUAL_VECTORSCOPE:
        render_vectorscope(fx, audio, touch, params, dst, src);
        break;
    case ORGANISM_VISUAL_CYMATICS:
        render_cymatics(fx, audio, touch, params, dst, src);
        break;
    default:
        return;
    }
    fx->tick++;
}
