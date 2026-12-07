/* Exhaustive checks of the shared organism pixel kernels against the
 * per-pixel integer math they replace. */
#include "organism_raster.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test_support.h"

static uint16_t reference_scale(uint16_t p, int keep)
{
    const int r = (p >> 11) & 31;
    const int g = (p >> 5) & 63;
    const int b = p & 31;
    return (uint16_t)(((r * keep / 100) << 11) | ((g * keep / 100) << 5) |
                      (b * keep / 100));
}

static uint16_t reference_mix(uint16_t cur, uint16_t prev, int keep)
{
    const int r = ((cur >> 11) & 31) * (100 - keep) / 100 +
                  ((prev >> 11) & 31) * keep / 100;
    const int g = ((cur >> 5) & 63) * (100 - keep) / 100 +
                  ((prev >> 5) & 63) * keep / 100;
    const int b = (cur & 31) * (100 - keep) / 100 + (prev & 31) * keep / 100;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static uint32_t rng_state = 0x12345678u;
static int s_sparse;

static uint16_t rng16(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    if (s_sparse) {
        /* Mostly black, so whole groups of pairs take the black path. */
        return (rng_state & 31u) == 0u ? (uint16_t)((rng_state >> 8) | 1u) : 0u;
    }
    /* A quarter black: the kernels special-case black pairs. */
    return (rng_state & 3u) == 0u ? 0u : (uint16_t)(rng_state >> 8);
}

static organism_trail_lut_t s_prev;
static organism_trail_lut_t s_cur;

static void test_scale_exhaustive(void)
{
    organism_trail_lut_init(&s_prev);
    for (int keep = 0; keep <= 100; keep++) {
        organism_trail_lut_set(&s_prev, keep);
        int bad = 0;
        for (uint32_t p = 0; p < 65536u; p++) {
            bad += organism_trail_scale(&s_prev, (uint16_t)p) !=
                   reference_scale((uint16_t)p, keep);
        }
        CHECK(bad == 0);
    }
}

static void test_mix_no_carry(void)
{
    /* The blend is exact only because the two scaled channels never carry;
     * check every channel pair at every keep. */
    for (int keep = 0; keep <= 100; keep++) {
        int bad = 0;
        for (int c = 0; c < 64; c++) {
            for (int p = 0; p < 64; p++) {
                const int sum = c * (100 - keep) / 100 + p * keep / 100;
                bad += sum > 63 || (c < 32 && p < 32 && sum > 31);
            }
        }
        CHECK(bad == 0);
    }
}

static void test_runs(void)
{
    enum { N = 1031 }; /* odd: exercises the scalar tail */
    static uint16_t src[N + 1];
    static uint16_t cur[N + 1];
    static uint16_t add[N + 1];
    static uint16_t dst[N + 1];
    organism_trail_lut_init(&s_prev);
    organism_trail_lut_init(&s_cur);
    for (int run = 0; run < 2 * 15; run++) {
        const int keep = (run % 15) * 7;
        s_sparse = run >= 15;
        organism_trail_lut_set(&s_prev, keep);
        organism_trail_lut_set(&s_cur, 100 - keep);
        for (int offset = 0; offset < 2; offset++) { /* aligned and not */
            for (int i = 0; i < N; i++) {
                src[offset + i] = rng16();
                cur[offset + i] = rng16();
                add[offset + i] = organism_trail_scale(&s_cur, cur[offset + i]);
            }
            int bad = 0;
            organism_trail_scale_run(dst + offset, src + offset, N, &s_prev);
            for (int i = 0; i < N; i++) {
                bad += dst[offset + i] != reference_scale(src[offset + i], keep);
            }
            organism_trail_blend_run(dst + offset, src + offset, add + offset, N,
                                     &s_prev);
            for (int i = 0; i < N; i++) {
                bad += dst[offset + i] !=
                       reference_mix(cur[offset + i], src[offset + i], keep);
            }
            organism_trail_blend_const_run(dst + offset, src + offset,
                                           add[offset], N, &s_prev);
            for (int i = 0; i < N; i++) {
                bad += dst[offset + i] !=
                       reference_mix(cur[offset], src[offset + i], keep);
            }
            memcpy(dst + offset, cur + offset, N * sizeof(uint16_t));
            organism_trail_mix_run(dst + offset, src + offset, N, &s_cur, &s_prev);
            for (int i = 0; i < N; i++) {
                bad += dst[offset + i] !=
                       reference_mix(cur[offset + i], src[offset + i], keep);
            }
            CHECK(bad == 0);
        }
    }
}

/* organism_line_advance_steep() against walking the loop, for every steep
 * line in a 41 x 41 neighbourhood and every step count. */
static void test_line_advance(void)
{
    int bad = 0;
    for (int x1 = -20; x1 <= 20; x1++) {
        for (int y1 = -20; y1 <= 20; y1++) {
            const int dx = abs(x1);
            const int dy = -abs(y1);
            if (dx > -dy) {
                continue;
            }
            const int sx = 0 < x1 ? 1 : -1;
            const int sy = 0 < y1 ? 1 : -1;
            int x = 7;
            int y = -3;
            int err = dx + dy;
            for (int n = 0;; n++) {
                int ax;
                int ay;
                int aerr;
                organism_line_advance_steep(7, -3, 7 + x1, -3 + y1, n, &ax, &ay,
                                            &aerr);
                bad += ax != x || ay != y || aerr != err;
                if (x == 7 + x1 && y == -3 + y1) {
                    break;
                }
                const int e2 = 2 * err;
                if (e2 >= dy) {
                    err += dy;
                    x += sx;
                }
                if (e2 <= dx) {
                    err += dx;
                    y += sy;
                } else {
                    bad++; /* a steep line must step y every iteration */
                }
            }
        }
    }
    CHECK(bad == 0);
}

static void test_expand_blocks(void)
{
    uint16_t colors[64];
    uint16_t line[250];
    for (int i = 0; i < 64; i++) {
        colors[i] = (uint16_t)(0x1000u + i);
    }
    for (int rotate = 0; rotate < 2; rotate++) {
        for (int width = 1; width <= 250; width += 37) {
            organism_expand_blocks(line, colors, width, rotate != 0);
            int bad = 0;
            for (int x = 0; x < width; x++) {
                const int phys = rotate ? width - 1 - x : x;
                bad += line[phys] != colors[x / 4];
            }
            CHECK(bad == 0);
        }
    }
}

int main(void)
{
    test_scale_exhaustive();
    test_mix_no_carry();
    test_runs();
    test_line_advance();
    test_expand_blocks();
    return test_report("test_organism_raster");
}
