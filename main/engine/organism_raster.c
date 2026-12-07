#include "organism_raster.h"

void organism_trail_lut_init(organism_trail_lut_t *lut)
{
    lut->keep = -1;
}

void organism_trail_lut_set(organism_trail_lut_t *lut, int keep)
{
    if (lut->keep == keep) {
        return;
    }
    lut->keep = keep;
    for (int i = 0; i < 2048; i++) {
        const int r = i >> 6;
        const int g = i & 63;
        lut->rg[i] = (uint16_t)(((r * keep / 100) << 11) | ((g * keep / 100) << 5));
    }
    for (int b = 0; b < 32; b++) {
        lut->b[b] = (uint16_t)(b * keep / 100);
    }
}

static inline uint32_t scale_pair(const organism_trail_lut_t *lut, uint32_t pair)
{
    const uint32_t lo = (uint32_t)lut->rg[(pair >> 5) & 0x7FFu] + lut->b[pair & 31u];
    const uint32_t hi = (uint32_t)lut->rg[pair >> 21] + lut->b[(pair >> 16) & 31u];
    return lo | (hi << 16);
}

static inline bool aligned4(const void *a, const void *b)
{
    return ((((uintptr_t)a) | ((uintptr_t)b)) & 3u) == 0u;
}

void organism_trail_mix_run(uint16_t *dst, const uint16_t *src, size_t n,
                            const organism_trail_lut_t *cur,
                            const organism_trail_lut_t *prev)
{
    size_t i = 0;
    if (aligned4(dst, src)) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        const size_t words = n / 2u;
        size_t w = 0;
        /* Groups of four pairs: an all-black group (the common case) costs
         * two loads per pair and no table lookups. scale_pair(0) is 0, so
         * a mixed group needs no per-pair test. */
        for (; w + 4u <= words; w += 4u) {
            const uint32_t n0 = d32[w], n1 = d32[w + 1u];
            const uint32_t n2 = d32[w + 2u], n3 = d32[w + 3u];
            const uint32_t b0 = s32[w], b1 = s32[w + 1u];
            const uint32_t b2 = s32[w + 2u], b3 = s32[w + 3u];
            if ((n0 | n1 | n2 | n3 | b0 | b1 | b2 | b3) == 0u) {
                continue;
            }
            d32[w] = scale_pair(cur, n0) + scale_pair(prev, b0);
            d32[w + 1u] = scale_pair(cur, n1) + scale_pair(prev, b1);
            d32[w + 2u] = scale_pair(cur, n2) + scale_pair(prev, b2);
            d32[w + 3u] = scale_pair(cur, n3) + scale_pair(prev, b3);
        }
        for (; w < words; w++) {
            d32[w] = scale_pair(cur, d32[w]) + scale_pair(prev, s32[w]);
        }
        i = words * 2u;
    }
    for (; i < n; i++) {
        dst[i] = (uint16_t)(organism_trail_scale(cur, dst[i]) +
                            organism_trail_scale(prev, src[i]));
    }
}

void organism_trail_scale_run(uint16_t *dst, const uint16_t *src, size_t n,
                              const organism_trail_lut_t *lut)
{
    size_t i = 0;
    if (aligned4(dst, src)) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        const size_t words = n / 2u;
        size_t w = 0;
        /* Black stays black: test four pairs at once so the common case
         * does no table work (the compiler otherwise computes the lookup
         * addresses before a per-pair test). */
        for (; w + 4u <= words; w += 4u) {
            const uint32_t p0 = s32[w], p1 = s32[w + 1u];
            const uint32_t p2 = s32[w + 2u], p3 = s32[w + 3u];
            if ((p0 | p1 | p2 | p3) == 0u) {
                d32[w] = 0u;
                d32[w + 1u] = 0u;
                d32[w + 2u] = 0u;
                d32[w + 3u] = 0u;
                continue;
            }
            d32[w] = scale_pair(lut, p0);
            d32[w + 1u] = scale_pair(lut, p1);
            d32[w + 2u] = scale_pair(lut, p2);
            d32[w + 3u] = scale_pair(lut, p3);
        }
        for (; w < words; w++) {
            d32[w] = scale_pair(lut, s32[w]);
        }
        i = words * 2u;
    }
    for (; i < n; i++) {
        dst[i] = organism_trail_scale(lut, src[i]);
    }
}

void organism_trail_blend_run(uint16_t *dst, const uint16_t *src,
                              const uint16_t *add, size_t n,
                              const organism_trail_lut_t *lut)
{
    size_t i = 0;
    if (aligned4(dst, src) && aligned4(add, dst)) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        const uint32_t *a32 = (const uint32_t *)add;
        const size_t words = n / 2u;
        size_t w = 0;
        /* Channel sums never carry (see organism_trail_lut_t). */
        for (; w + 4u <= words; w += 4u) {
            const uint32_t p0 = s32[w], p1 = s32[w + 1u];
            const uint32_t p2 = s32[w + 2u], p3 = s32[w + 3u];
            if ((p0 | p1 | p2 | p3) == 0u) {
                d32[w] = a32[w];
                d32[w + 1u] = a32[w + 1u];
                d32[w + 2u] = a32[w + 2u];
                d32[w + 3u] = a32[w + 3u];
                continue;
            }
            d32[w] = a32[w] + scale_pair(lut, p0);
            d32[w + 1u] = a32[w + 1u] + scale_pair(lut, p1);
            d32[w + 2u] = a32[w + 2u] + scale_pair(lut, p2);
            d32[w + 3u] = a32[w + 3u] + scale_pair(lut, p3);
        }
        for (; w < words; w++) {
            d32[w] = a32[w] + scale_pair(lut, s32[w]);
        }
        i = words * 2u;
    }
    for (; i < n; i++) {
        dst[i] = (uint16_t)(add[i] + organism_trail_scale(lut, src[i]));
    }
}

void organism_trail_blend_const_run(uint16_t *dst, const uint16_t *src,
                                    uint16_t add, size_t n,
                                    const organism_trail_lut_t *lut)
{
    size_t i = 0;
    if (aligned4(dst, src)) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t *s32 = (const uint32_t *)src;
        const uint32_t add2 = (uint32_t)add | ((uint32_t)add << 16);
        const size_t words = n / 2u;
        size_t w = 0;
        for (; w + 4u <= words; w += 4u) {
            const uint32_t p0 = s32[w], p1 = s32[w + 1u];
            const uint32_t p2 = s32[w + 2u], p3 = s32[w + 3u];
            if ((p0 | p1 | p2 | p3) == 0u) {
                d32[w] = add2;
                d32[w + 1u] = add2;
                d32[w + 2u] = add2;
                d32[w + 3u] = add2;
                continue;
            }
            d32[w] = add2 + scale_pair(lut, p0);
            d32[w + 1u] = add2 + scale_pair(lut, p1);
            d32[w + 2u] = add2 + scale_pair(lut, p2);
            d32[w + 3u] = add2 + scale_pair(lut, p3);
        }
        for (; w < words; w++) {
            d32[w] = add2 + scale_pair(lut, s32[w]);
        }
        i = words * 2u;
    }
    for (; i < n; i++) {
        dst[i] = (uint16_t)(add + organism_trail_scale(lut, src[i]));
    }
}

void organism_fill_run(uint16_t *dst, uint16_t color, size_t n)
{
    size_t i = 0;
    if (((uintptr_t)dst & 3u) == 0u) {
        uint32_t *d32 = (uint32_t *)dst;
        const uint32_t pair = (uint32_t)color | ((uint32_t)color << 16);
        const size_t words = n / 2u;
        for (size_t w = 0; w < words; w++) {
            d32[w] = pair;
        }
        i = words * 2u;
    }
    for (; i < n; i++) {
        dst[i] = color;
    }
}

void organism_expand_blocks(uint16_t *line, const uint16_t *colors, int width,
                            bool rotate)
{
    const int full = width / 4;
    if (!rotate) {
        for (int bx = 0; bx < full; bx++) {
            const uint16_t c = colors[bx];
            uint16_t *out = line + bx * 4;
            out[0] = c;
            out[1] = c;
            out[2] = c;
            out[3] = c;
        }
        for (int x = full * 4; x < width; x++) {
            line[x] = colors[full];
        }
        return;
    }
    /* Logical x lands at width - 1 - x. */
    for (int bx = 0; bx < full; bx++) {
        const uint16_t c = colors[bx];
        uint16_t *out = line + width - 4 - bx * 4;
        out[0] = c;
        out[1] = c;
        out[2] = c;
        out[3] = c;
    }
    for (int x = full * 4; x < width; x++) {
        line[width - 1 - x] = colors[full];
    }
}
