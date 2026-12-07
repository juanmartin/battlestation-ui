#pragma once

/*
 * Shared full-frame pixel kernels for the organism renderers.
 *
 * Frames are RGB565, width x height, optionally stored rotated by 180
 * degrees (physical index = pixel count - 1 - logical index, so a logical
 * row maps to one physical row with its pixels reversed). On the panel the
 * frames live in PSRAM behind a write-allocate cache: every cache line
 * touched costs about a microsecond, so the renderers build a logical row in
 * a small line buffer and stream whole physical rows exactly once, and the
 * per-pixel trail work is a table lookup.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Exact per-channel trail scaling: each 5/6/5-bit channel c of a pixel
 * becomes floor(c * keep / 100), the same integer math the renderers used
 * per pixel. Two such scalings with keep and 100 - keep add without carries
 * between channels, so a trail blend is lut_a(cur) + lut_b(prev).
 */
typedef struct {
    int keep;          /* percent the tables hold; -1 before the first set */
    uint16_t rg[2048]; /* indexed by pixel >> 5: red and green, shifted */
    uint16_t b[32];    /* indexed by pixel & 31 */
} organism_trail_lut_t;

void organism_trail_lut_init(organism_trail_lut_t *lut);

/* Rebuilds the tables only when keep changes. */
void organism_trail_lut_set(organism_trail_lut_t *lut, int keep);

static inline uint16_t organism_trail_scale(const organism_trail_lut_t *lut,
                                            uint16_t pixel)
{
    return (uint16_t)(lut->rg[pixel >> 5] + lut->b[pixel & 31u]);
}

/* In place: dst[i] = cur(dst[i]) + prev(src[i]), the trail blend of a
 * finished frame with the previous one (cur holds 100 - keep). */
void organism_trail_mix_run(uint16_t *dst, const uint16_t *src, size_t n,
                            const organism_trail_lut_t *cur,
                            const organism_trail_lut_t *prev);

/* dst[i] = scale(src[i]) for n pixels (index order is irrelevant, so this
 * works on a whole rotated frame). dst and src may not overlap. */
void organism_trail_scale_run(uint16_t *dst, const uint16_t *src, size_t n,
                              const organism_trail_lut_t *lut);

/* dst[i] = add[i] + scale(src[i]); add holds pixels already scaled by the
 * complementary table. */
void organism_trail_blend_run(uint16_t *dst, const uint16_t *src,
                              const uint16_t *add, size_t n,
                              const organism_trail_lut_t *lut);

/* dst[i] = add + scale(src[i]) for a constant pre-scaled pixel. */
void organism_trail_blend_const_run(uint16_t *dst, const uint16_t *src,
                                    uint16_t add, size_t n,
                                    const organism_trail_lut_t *lut);

/* Fills n pixels with one color. */
void organism_fill_run(uint16_t *dst, uint16_t color, size_t n);

/* Physical row of logical row y. */
static inline uint16_t *organism_phys_row(uint16_t *frame, int width,
                                          int height, bool rotate, int y)
{
    const int row = rotate ? height - 1 - y : y;
    return frame + (size_t)row * (size_t)width;
}

static inline const uint16_t *organism_phys_row_const(const uint16_t *frame,
                                                      int width, int height,
                                                      bool rotate, int y)
{
    const int row = rotate ? height - 1 - y : y;
    return frame + (size_t)row * (size_t)width;
}

/*
 * Expands one color per 4-pixel block of a logical row into a line in
 * physical order (reversed when rotated). colors holds (width + 3) / 4
 * entries; the last block may be partial.
 */
void organism_expand_blocks(uint16_t *line, const uint16_t *colors, int width,
                            bool rotate);

/*
 * The renderers draw lines with the all-octant Bresenham loop
 *
 *   dx = |x1 - x0|, dy = -|y1 - y0|, err = dx + dy
 *   loop: plot; e2 = 2 * err; if (e2 >= dy) { err += dy; x += sx; }
 *                             if (e2 <= dx) { err += dx; y += sy; }
 *
 * For a steep line (dx <= -dy) every iteration steps y, so the state after
 * n iterations has a closed form. This returns it, so a line clipped to a
 * band of rows can start at the band instead of walking to it.
 */
static inline void organism_line_advance_steep(int x0, int y0, int x1, int y1,
                                               int n, int *x, int *y, int *err)
{
    const int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    const int d = y1 > y0 ? y1 - y0 : y0 - y1; /* -dy, > 0 when n > 0 */
    const int sx = x0 < x1 ? 1 : -1;
    const int sy = y0 < y1 ? 1 : -1;
    /* x steps taken in the first n iterations */
    /* 32-bit division where it cannot overflow (every frame here); the
     * 64-bit one is a library call on this CPU. */
    const int m = d <= 0 ? 0
                  : dx < 32768 && n < 32768 && d < 32768
                      ? (2 * dx * n + d) / (2 * d)
                      : (int)((2LL * dx * n + d) / (2LL * d));
    *x = x0 + sx * m;
    *y = y0 + sy * n;
    *err = dx - d + n * dx - m * d;
}
