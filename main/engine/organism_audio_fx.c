#include "organism_audio_fx.h"
#include "organism_prof.h"

#include <math.h>
#include <string.h>

#define AFX_HISTORY_COLS 128
#define AFX_HISTORY_ROWS 128
#define AFX_3D_ROWS 64
#define AFX_BLOCK 4
#define AFX_TWO_PI 6.283185307179586476925286766559

typedef struct {
    uint8_t at;
    uint8_t r;
    uint8_t g;
    uint8_t b;
} afx_stop_t;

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

static void begin_frame(const organism_audio_fx_t *fx, uint16_t *dst,
                        const uint16_t *src, int trail)
{
    ORGANISM_PROF_BEGIN(prof_start);
    if (src == NULL || trail <= 0) {
        memset(dst, 0, (size_t)fx->width * fx->height * sizeof(uint16_t));
        ORGANISM_PROF_END(prof_start, ORGANISM_PROF_TRAIL);
        return;
    }
    int keep = trail;
    for (size_t i = 0; i < (size_t)fx->width * fx->height; i++) {
        uint16_t old = src[i];
        int r = (old >> 11) & 31;
        int g = (old >> 5) & 63;
        int b = old & 31;
        dst[i] = (uint16_t)(((r * keep / 100) << 11) |
                            ((g * keep / 100) << 5) | (b * keep / 100));
    }
    ORGANISM_PROF_END(prof_start, ORGANISM_PROF_TRAIL);
}

static void apply_trail(const organism_audio_fx_t *fx, uint16_t *dst,
                        const uint16_t *src, int trail)
{
    if (src == NULL || trail <= 0) {
        return;
    }
    ORGANISM_PROF_BEGIN(prof_start);
    int keep = trail;
    for (size_t i = 0; i < (size_t)fx->width * fx->height; i++) {
        uint16_t current = dst[i];
        uint16_t previous = src[i];
        int r = ((current >> 11) & 31) * (100 - keep) / 100 +
                ((previous >> 11) & 31) * keep / 100;
        int g = ((current >> 5) & 63) * (100 - keep) / 100 +
                ((previous >> 5) & 63) * keep / 100;
        int b = (current & 31) * (100 - keep) / 100 +
                (previous & 31) * keep / 100;
        dst[i] = (uint16_t)((r << 11) | (g << 5) | b);
    }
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

    for (int py = 0; py < fx->height; py += AFX_BLOCK) {
        int row = clamp_int(py * AFX_HISTORY_ROWS / fx->height, 0,
                            AFX_HISTORY_ROWS - 1);
        for (int px = 0; px < fx->width; px += AFX_BLOCK) {
            int col = clamp_int(px * AFX_HISTORY_COLS / fx->width, 0,
                                AFX_HISTORY_COLS - 1);
            int value = fx->spectrogram[row * AFX_HISTORY_COLS + col];
            int age = row * 55 / (AFX_HISTORY_ROWS - 1);
            value = value * (100 - age * (100 - params->trail) / 100) / 100;
            fill_block(fx, dst, px, py, AFX_BLOCK, AFX_BLOCK,
                       fx->palette[0][clamp_int(value, 0, 255)]);
        }
    }
    for (int col = 0; col <= 8; col++) {
        int x = col * (fx->width - 1) / 8;
        for (int y = 0; y < fx->height; y += 8) {
            put_pixel(fx, dst, x, y, 0x2104u);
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

    ORGANISM_PROF_BEGIN(prof_clear);
    memset(dst, 0, (size_t)fx->width * fx->height * sizeof(uint16_t));
    ORGANISM_PROF_END(prof_clear, ORGANISM_PROF_TRAIL);
    int horizon = fx->height * 24 / 100;
    for (int y = 0; y < horizon; y += AFX_BLOCK) {
        int shade = 3 + y * 10 / (horizon > 0 ? horizon : 1);
        fill_block(fx, dst, 0, y, fx->width, AFX_BLOCK,
                   rgb565(1, shade / 2, shade));
    }
    draw_line(fx, dst, 0, horizon, fx->width - 1, horizon, 0x18C3u);

    int yaw = touch->active ? (touch->x - fx->width / 2) / 2 : 0;
    int tilt = touch->active ? (touch->y - fx->height / 2) / 5 : 0;
    for (int row = AFX_3D_ROWS - 1; row >= 0; row--) {
        int depth = AFX_3D_ROWS - 1 - row; /* 0 far, 127 near */
        int width = fx->width * (15 + depth * 85 / (AFX_3D_ROWS - 1)) / 100;
        int left = (fx->width - width) / 2 + yaw * (AFX_3D_ROWS - row) /
                                               AFX_3D_ROWS;
        int baseline = horizon +
                       (fx->height - horizon - 28) * depth /
                           (AFX_3D_ROWS - 1) + tilt * depth /
                           (AFX_3D_ROWS - 1);
        int previous_x = left;
        int previous_line_y = baseline;
        for (int col = 0; col < AFX_HISTORY_COLS; col++) {
            int value = fx->spectrogram_3d[row * AFX_HISTORY_COLS + col];
            int amplitude = 3 + (fx->height - horizon) * 34 / 100;
            int top = baseline - value * amplitude / 255;
            int x = left + col * (width - 1) / (AFX_HISTORY_COLS - 1);
            uint16_t color = fx->palette[1]
                [clamp_int(30 + value * 3 / 4 + depth * 70 / 128, 0, 255)];
            if (col > 0) {
                draw_line(fx, dst, previous_x, previous_line_y, x, top, color);
            }
            if (col % 16 == 0) {
                draw_line(fx, dst, x, baseline, x, top,
                          fx->palette[1][35 + depth / 2]);
            }
            previous_x = x;
            previous_line_y = top;
        }
    }
    apply_trail(fx, dst, src, params->trail / 2);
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
    for (int y = 0; y < fx->height; y += AFX_BLOCK) {
        int ny = y * 512 / fx->height;
        for (int x = 0; x < fx->width; x += AFX_BLOCK) {
            int nx = x * 512 / fx->width;
            int osc_nx = afx_sin(fx, nx * fx->mode_n_q8 / 256 + phase);
            int osc_ny = afx_sin(fx, ny * fx->mode_m_q8 / 256 - phase);
            int osc_mx = afx_sin(fx, nx * fx->mode_m_q8 / 256 + phase / 2);
            int osc_my = afx_sin(fx, ny * fx->mode_n_q8 / 256 - phase / 2);
            int pattern = (osc_nx * osc_ny / 32768 +
                           osc_mx * osc_my / 32768) / 2;
            pattern = pattern < 0 ? -pattern : pattern;
            int sharpness = 225 + (int)(fx->dominant_smooth / 352.0f);
            int value = 255 - pattern * sharpness / 32768;
            value = value * (45 + (int)(fx->level_smooth * 180.0f)) / 225;
            value += (int)(fx->bass_smooth * 28.0f);
            if (touch->active) {
                int dx = x - touch->x;
                int dy = y - touch->y;
                int distance = dx * dx + dy * dy;
                if (distance < 220 * 220) {
                    value += (220 * 220 - distance) / (220 * 6);
                }
            }
            fill_block(fx, dst, x, y, AFX_BLOCK, AFX_BLOCK,
                       sand_palette(fx, value));
        }
    }
    apply_trail(fx, dst, src, params->trail / 3);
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
    if (fx->spectrogram == NULL || fx->spectrogram_3d == NULL) {
        organism_audio_fx_destroy(fx);
        return NULL;
    }
    for (int i = 0; i < 256; i++) {
        fx->sin_table[i] = (int16_t)lrintf(sinf((float)AFX_TWO_PI * i / 256.0f) *
                                           32767.0f);
    }
    build_palettes(fx);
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
    free_fn(fx);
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
