#include "organism_engine.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test_support.h"

#define TEST_WIDTH 256
#define TEST_HEIGHT 150
#define TEST_PARTICLES 512
#define TEST_FRAMES 300
#define TEST_PIXELS ((size_t)TEST_WIDTH * (size_t)TEST_HEIGHT)

typedef struct {
    organism_engine_t *engine;
    uint16_t *buffers[ORGANISM_BUFFER_COUNT];
} fixture_t;

static void *host_alloc(size_t size)
{
    return malloc(size);
}

static void host_free(void *ptr)
{
    free(ptr);
}

static void fixture_free(fixture_t *fixture)
{
    organism_engine_destroy(fixture->engine);
    fixture->engine = NULL;
    for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
        free(fixture->buffers[i]);
        fixture->buffers[i] = NULL;
    }
}

static bool fixture_init_ex(fixture_t *fixture, uint32_t seed, bool rotate_180,
                            bool with_buffers)
{
    memset(fixture, 0, sizeof(*fixture));

    if (with_buffers) {
        for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
            fixture->buffers[i] = malloc(TEST_PIXELS * sizeof(uint16_t));
            if (fixture->buffers[i] == NULL) {
                fixture_free(fixture);
                return false;
            }
        }
    }

    organism_engine_config_t cfg = {
        .width = TEST_WIDTH,
        .height = TEST_HEIGHT,
        .particle_count = TEST_PARTICLES,
        .buffers = { fixture->buffers[0], fixture->buffers[1],
                     fixture->buffers[2] },
        .alloc = host_alloc,
        .free = host_free,
        .seed = seed,
        .rotate_180 = rotate_180,
    };
    fixture->engine = organism_engine_create(&cfg);
    if (fixture->engine == NULL) {
        fixture_free(fixture);
        return false;
    }
    return true;
}

static bool fixture_init(fixture_t *fixture, uint32_t seed)
{
    return fixture_init_ex(fixture, seed, false, true);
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

static size_t count_nonzero(const uint16_t *pixels, size_t count)
{
    size_t nonzero = 0;
    for (size_t i = 0; i < count; i++) {
        if (pixels[i] != 0) {
            nonzero++;
        }
    }
    return nonzero;
}

static organism_audio_t audio_for_frame(int frame)
{
    float t = (float)frame;
    organism_audio_t audio;
    memset(&audio, 0, sizeof(audio));
    audio.bass = 0.5f + 0.5f * sinf(t * 0.13f);
    audio.mid = 0.5f + 0.5f * sinf(t * 0.071f + 1.3f);
    audio.treble = 0.5f + 0.5f * sinf(t * 0.17f + 2.1f);
    audio.level = 0.45f + 0.55f * (0.5f + 0.5f * sinf(t * 0.043f));
    for (int i = 0; i < ORGANISM_AUDIO_BANDS; i++) {
        float wave = 0.5f + 0.5f * sinf(t * (0.031f + i * 0.002f) + i);
        audio.bands[i] = (uint8_t)(wave * 255.0f);
        float spectrum = 0.5f + 0.5f * sinf(
            t * (0.023f + i * 0.001f) + i * 0.4f);
        audio.spectrum[i] = (uint8_t)(spectrum * 255.0f);
    }
    audio.wave_count = ORGANISM_WAVE_SAMPLES;
    for (int i = 0; i < ORGANISM_WAVE_SAMPLES; i++) {
        float sample = (float)i / (float)ORGANISM_WAVE_SAMPLES;
        audio.wave_l[i] = (int16_t)(18000.0f * sinf(t * 0.09f + sample * 12.0f));
        audio.wave_r[i] = (int16_t)(15000.0f * sinf(t * 0.09f + sample * 12.0f +
                                                   0.65f));
    }
    audio.dominant_hz = 110.0f + 55.0f * (1.0f + sinf(t * 0.05f));
    return audio;
}

static organism_touch_t touch_for_frame(int frame)
{
    organism_touch_t touch;
    touch.active = (frame % 37) != 0;
    int x = (frame * 5) % (TEST_WIDTH + 60) - 30;
    int y = TEST_HEIGHT / 2 +
            (int)(0.35f * (float)TEST_HEIGHT * sinf((float)frame * 0.09f));
    touch.x = (int16_t)x;
    touch.y = (int16_t)y;
    return touch;
}

static void test_create_validation(void)
{
    uint16_t *buffers[ORGANISM_BUFFER_COUNT] = { NULL, NULL, NULL };

    for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
        buffers[i] = malloc(TEST_PIXELS * sizeof(uint16_t));
        CHECK(buffers[i] != NULL);
    }
    if (buffers[0] == NULL || buffers[1] == NULL || buffers[2] == NULL) {
        for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
            free(buffers[i]);
        }
        return;
    }

    organism_engine_config_t cfg = {
        .width = TEST_WIDTH,
        .height = TEST_HEIGHT,
        .particle_count = TEST_PARTICLES,
        .buffers = { buffers[0], buffers[1], buffers[2] },
        .alloc = host_alloc,
        .free = host_free,
        .seed = 1u,
    };

    CHECK(organism_engine_create(NULL) == NULL);
    CHECK(organism_engine_step(NULL) == -1);
    organism_engine_set_audio(NULL, NULL);
    organism_engine_set_touch(NULL, NULL);
    cfg.particle_count = 0;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.particle_count = 4097;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.particle_count = TEST_PARTICLES;
    cfg.width = 0;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.width = TEST_WIDTH;
    cfg.height = -1;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.height = TEST_HEIGHT;
    cfg.alloc = NULL;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.alloc = host_alloc;
    cfg.free = NULL;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.free = host_free;
    cfg.buffers[1] = NULL;
    CHECK(organism_engine_create(&cfg) == NULL);
    cfg.buffers[1] = buffers[1];

    organism_engine_t *engine = organism_engine_create(&cfg);
    CHECK(engine != NULL);
    if (engine != NULL) {
        for (int i = 0; i < (int)ORGANISM_BUFFER_COUNT; i++) {
            CHECK(organism_engine_buffer(engine, i) == buffers[i]);
            CHECK(count_nonzero(buffers[i], TEST_PIXELS) == 0);
        }
        CHECK(organism_engine_buffer(engine, -1) == NULL);
        CHECK(organism_engine_buffer(engine, 3) == NULL);
        organism_engine_destroy(engine);
    }

    organism_engine_destroy(NULL);
    for (size_t i = 0; i < ORGANISM_BUFFER_COUNT; i++) {
        free(buffers[i]);
    }
}

static void test_determinism_and_rotation(void)
{
    fixture_t a;
    fixture_t b;
    fixture_t c;

    CHECK(fixture_init(&a, 0x12345678u));
    CHECK(fixture_init(&b, 0x12345678u));
    bool have_c = fixture_init(&c, 0x87654321u);
    CHECK(have_c);
    if (a.engine == NULL || b.engine == NULL) {
        fixture_free(&a);
        fixture_free(&b);
        fixture_free(&c);
        return;
    }

    uint64_t sum_a = 1469598103934665603ull;
    uint64_t sum_b = 1469598103934665603ull;
    uint64_t sum_c = 1469598103934665603ull;
    uint64_t first_hash[ORGANISM_BUFFER_COUNT] = { 0 };
    uint64_t last_hash[ORGANISM_BUFFER_COUNT] = { 0 };
    bool first_seen[ORGANISM_BUFFER_COUNT] = { false };
    int previous = -1;
    size_t last_nonzero = 0;

    for (int frame = 0; frame < TEST_FRAMES; frame++) {
        organism_audio_t audio = audio_for_frame(frame);
        organism_touch_t touch = touch_for_frame(frame);

        if (frame == 100) {
            audio.bass = NAN;
        } else if (frame == 101) {
            audio.mid = INFINITY;
        } else if (frame == 102) {
            audio.treble = -INFINITY;
            audio.level = 2.0f;
        } else if (frame == 103) {
            touch.active = true;
            touch.x = INT16_MAX;
            touch.y = INT16_MIN;
        }

        organism_engine_set_audio(a.engine, &audio);
        organism_engine_set_audio(b.engine, &audio);
        organism_engine_set_touch(a.engine, &touch);
        organism_engine_set_touch(b.engine, &touch);
        if (have_c) {
            organism_engine_set_audio(c.engine, &audio);
            organism_engine_set_touch(c.engine, &touch);
        }

        int index_a = organism_engine_step(a.engine);
        int index_b = organism_engine_step(b.engine);
        int index_c = have_c ? organism_engine_step(c.engine) : -1;

        CHECK(index_a >= 0 && index_a < (int)ORGANISM_BUFFER_COUNT);
        CHECK(index_a == index_b);
        if (previous >= 0) {
            CHECK(index_a == (previous + 1) % (int)ORGANISM_BUFFER_COUNT);
        }
        previous = index_a;

        const uint16_t *pixels_a = organism_engine_buffer(a.engine, index_a);
        const uint16_t *pixels_b = organism_engine_buffer(b.engine, index_b);
        CHECK(pixels_a == a.buffers[index_a]);
        CHECK(pixels_b == b.buffers[index_b]);

        uint64_t hash_a = hash_pixels(pixels_a, TEST_PIXELS);
        uint64_t hash_b = hash_pixels(pixels_b, TEST_PIXELS);
        CHECK(hash_a == hash_b);

        sum_a = (sum_a ^ hash_a) * 1099511628211ull;
        sum_b = (sum_b ^ hash_b) * 1099511628211ull;

        if (have_c) {
            const uint16_t *pixels_c = organism_engine_buffer(c.engine, index_c);
            uint64_t hash_c = hash_pixels(pixels_c, TEST_PIXELS);
            sum_c = (sum_c ^ hash_c) * 1099511628211ull;
        }

        if (!first_seen[index_a]) {
            first_seen[index_a] = true;
            first_hash[index_a] = hash_a;
        }
        last_hash[index_a] = hash_a;
        last_nonzero = count_nonzero(pixels_a, TEST_PIXELS);

        if (frame > 10) {
            CHECK(last_nonzero > 0);
        }
    }

    CHECK(sum_a == sum_b);
    if (have_c) {
        CHECK(sum_c != sum_a);
    }
    CHECK(last_nonzero > 0);

    for (int i = 0; i < (int)ORGANISM_BUFFER_COUNT; i++) {
        CHECK(first_seen[i]);
        CHECK(first_hash[i] != last_hash[i]);
        CHECK(count_nonzero(a.buffers[i], TEST_PIXELS) > 0);
    }

    fixture_free(&a);
    fixture_free(&b);
    fixture_free(&c);
}

static void test_invalid_inputs(void)
{
    fixture_t fixture;
    CHECK(fixture_init(&fixture, 7u));
    if (fixture.engine == NULL) {
        fixture_free(&fixture);
        return;
    }

    organism_audio_t audio = {
        .bass = NAN, .mid = INFINITY, .treble = -INFINITY, .level = -5.0f,
    };
    organism_touch_t touch = { 32000, -32000, true };

    for (int frame = 0; frame < 8; frame++) {
        organism_engine_set_audio(fixture.engine, &audio);
        organism_engine_set_touch(fixture.engine, &touch);
        int index = organism_engine_step(fixture.engine);
        CHECK(index >= 0 && index < (int)ORGANISM_BUFFER_COUNT);
        const uint16_t *pixels = organism_engine_buffer(fixture.engine, index);
        CHECK(pixels != NULL);
        CHECK(count_nonzero(pixels, TEST_PIXELS) > 0);
    }

    organism_engine_set_audio(fixture.engine, NULL);
    organism_engine_set_touch(fixture.engine, NULL);
    CHECK(organism_engine_step(fixture.engine) >= 0);

    fixture_free(&fixture);
}

static void test_touch_reaction(void)
{
    fixture_t quiet;
    fixture_t touched;
    CHECK(fixture_init(&quiet, 0x42u));
    CHECK(fixture_init(&touched, 0x42u));
    if (quiet.engine == NULL || touched.engine == NULL) {
        fixture_free(&quiet);
        fixture_free(&touched);
        return;
    }

    organism_audio_t audio = {
        .bass = 0.2f, .mid = 0.3f, .treble = 0.4f, .level = 0.5f,
    };
    organism_touch_t none = { 0, 0, false };
    organism_touch_t touch = { TEST_WIDTH / 2, TEST_HEIGHT / 2, true };

    uint64_t quiet_sum = 0;
    uint64_t touched_sum = 0;
    for (int frame = 0; frame < 40; frame++) {
        organism_touch_t t = (frame >= 5) ? touch : none;
        organism_engine_set_audio(quiet.engine, &audio);
        organism_engine_set_audio(touched.engine, &audio);
        organism_engine_set_touch(quiet.engine, &none);
        organism_engine_set_touch(touched.engine, &t);

        int qi = organism_engine_step(quiet.engine);
        int ti = organism_engine_step(touched.engine);
        CHECK(qi >= 0 && ti >= 0);
        quiet_sum = (quiet_sum ^ hash_pixels(organism_engine_buffer(quiet.engine, qi),
                                             TEST_PIXELS)) *
                    1099511628211ull;
        touched_sum =
            (touched_sum ^ hash_pixels(organism_engine_buffer(touched.engine, ti),
                                       TEST_PIXELS)) *
            1099511628211ull;
    }

    /* A tap must be visible even with identical audio and seed. */
    CHECK(quiet_sum != touched_sum);

    /* The next tap after a release must also be accepted. */
    organism_engine_set_touch(touched.engine, &none);
    CHECK(organism_engine_step(touched.engine) >= 0);
    organism_engine_set_touch(touched.engine, &touch);
    CHECK(organism_engine_step(touched.engine) >= 0);

    fixture_free(&quiet);
    fixture_free(&touched);
}

static void test_all_visuals(void)
{
    CHECK(ORGANISM_VISUAL_COUNT == 11);

    for (int visual = 0; visual < ORGANISM_VISUAL_COUNT; visual++) {
        fixture_t *a = &(fixture_t){ 0 };
        fixture_t *b = &(fixture_t){ 0 };
        CHECK(fixture_init(a, 0x1234u + (uint32_t)visual));
        CHECK(fixture_init(b, 0x1234u + (uint32_t)visual));
        CHECK(organism_engine_get_visual(a->engine) == ORGANISM_VISUAL_DRIFT);
        organism_engine_set_visual(a->engine, (organism_visual_t)visual);
        organism_engine_set_visual(b->engine, (organism_visual_t)visual);
        organism_engine_set_visual(a->engine, ORGANISM_VISUAL_COUNT);
        CHECK(organism_engine_get_visual(a->engine) == (organism_visual_t)visual);

        uint64_t sequence = 0;
        for (int frame = 0; frame < 50; frame++) {
            organism_audio_t audio = audio_for_frame(frame);
            organism_touch_t touch = touch_for_frame(frame);
            organism_engine_set_audio(a->engine, &audio);
            organism_engine_set_audio(b->engine, &audio);
            organism_engine_set_touch(a->engine, &touch);
            organism_engine_set_touch(b->engine, &touch);
            int ai = organism_engine_step(a->engine);
            int bi = organism_engine_step(b->engine);
            CHECK(ai == bi && ai >= 0);
            const uint16_t *ap = organism_engine_buffer(a->engine, ai);
            const uint16_t *bp = organism_engine_buffer(b->engine, bi);
            uint64_t ah = hash_pixels(ap, TEST_PIXELS);
            CHECK(ah == hash_pixels(bp, TEST_PIXELS));
            CHECK(count_nonzero(ap, TEST_PIXELS) > 100);
            sequence = (sequence ^ ah) * 1099511628211ull;
            if (frame == 49) {
                CHECK(sequence != 0);
            }
        }
        fixture_free(a);
        fixture_free(b);
    }
}

static void test_visual_inputs(void)
{
    organism_touch_t none = { 0, 0, false };
    organism_touch_t touch = { TEST_WIDTH * 2 / 3, TEST_HEIGHT / 2, true };

    for (int visual = 0; visual < ORGANISM_VISUAL_COUNT; visual++) {
        {
            fixture_t *quiet = &(fixture_t){ 0 };
            fixture_t *touched = &(fixture_t){ 0 };
            CHECK(fixture_init(quiet, 0x5000u + (uint32_t)visual));
            CHECK(fixture_init(touched, 0x5000u + (uint32_t)visual));
            organism_engine_set_visual(quiet->engine, (organism_visual_t)visual);
            organism_engine_set_visual(touched->engine, (organism_visual_t)visual);
            uint64_t sums[2] = { 0, 0 };
            for (int frame = 0; frame < 30; frame++) {
                organism_audio_t audio = audio_for_frame(frame);
                organism_touch_t t = frame >= 4 ? touch : none;
                organism_engine_set_audio(quiet->engine, &audio);
                organism_engine_set_audio(touched->engine, &audio);
                organism_engine_set_touch(quiet->engine, &none);
                organism_engine_set_touch(touched->engine, &t);
                int qi = organism_engine_step(quiet->engine);
                int ti = organism_engine_step(touched->engine);
                sums[0] = (sums[0] ^ hash_pixels(
                    organism_engine_buffer(quiet->engine, qi), TEST_PIXELS)) *
                    1099511628211ull;
                sums[1] = (sums[1] ^ hash_pixels(
                    organism_engine_buffer(touched->engine, ti), TEST_PIXELS)) *
                    1099511628211ull;
            }
            CHECK(sums[0] != sums[1]);
            fixture_free(quiet);
            fixture_free(touched);
        }

        {
            fixture_t *soft = &(fixture_t){ 0 };
            fixture_t *loud = &(fixture_t){ 0 };
            CHECK(fixture_init(soft, 0x6000u + (uint32_t)visual));
            CHECK(fixture_init(loud, 0x6000u + (uint32_t)visual));
            organism_engine_set_visual(soft->engine, (organism_visual_t)visual);
            organism_engine_set_visual(loud->engine, (organism_visual_t)visual);
            uint64_t sums[2] = { 0, 0 };
            for (int frame = 0; frame < 24; frame++) {
                organism_audio_t audio = audio_for_frame(frame);
                organism_audio_t loud_audio = audio;
                loud_audio.bass = 1.0f;
                loud_audio.mid = 1.0f;
                loud_audio.treble = 1.0f;
                loud_audio.level = 1.0f;
                memset(loud_audio.bands, 255, sizeof(loud_audio.bands));
                memset(loud_audio.spectrum, 255, sizeof(loud_audio.spectrum));
                loud_audio.dominant_hz = 440.0f;
                audio.bass = 0.0f;
                audio.mid = 0.0f;
                audio.treble = 0.0f;
                audio.level = 0.0f;
                audio.dominant_hz = 0.0f;
                audio.wave_count = 0;
                memset(audio.bands, 0, sizeof(audio.bands));
                memset(audio.spectrum, 0, sizeof(audio.spectrum));
                organism_engine_set_audio(soft->engine, &audio);
                organism_engine_set_audio(loud->engine, &loud_audio);
                organism_engine_set_touch(soft->engine, &none);
                organism_engine_set_touch(loud->engine, &none);
                int si = organism_engine_step(soft->engine);
                int li = organism_engine_step(loud->engine);
                sums[0] = (sums[0] ^ hash_pixels(
                    organism_engine_buffer(soft->engine, si), TEST_PIXELS)) *
                    1099511628211ull;
                sums[1] = (sums[1] ^ hash_pixels(
                    organism_engine_buffer(loud->engine, li), TEST_PIXELS)) *
                    1099511628211ull;
            }
            if (visual == ORGANISM_VISUAL_RIPPLE ||
                visual == ORGANISM_VISUAL_AURORA) {
                CHECK(sums[0] == sums[1]);
            } else {
                CHECK(sums[0] != sums[1]);
            }
            fixture_free(soft);
            fixture_free(loud);
        }
    }
}

static void test_physical_rotation_and_direct_path(void)
{
    organism_touch_t none = { 0, 0, false };
    for (int visual = 0; visual < ORGANISM_VISUAL_COUNT; visual++) {
        fixture_t *normal = &(fixture_t){ 0 };
        fixture_t *rotated = &(fixture_t){ 0 };
        CHECK(fixture_init_ex(normal, 0x7300u + (uint32_t)visual, false, true));
        CHECK(fixture_init_ex(rotated, 0x7300u + (uint32_t)visual, true, true));
        organism_engine_set_visual(normal->engine, (organism_visual_t)visual);
        organism_engine_set_visual(rotated->engine, (organism_visual_t)visual);
        for (int frame = 0; frame < 12; frame++) {
            organism_audio_t audio = audio_for_frame(frame);
            organism_touch_t touch = touch_for_frame(frame);
            organism_engine_set_audio(normal->engine, &audio);
            organism_engine_set_audio(rotated->engine, &audio);
            organism_engine_set_touch(normal->engine, &touch);
            organism_engine_set_touch(rotated->engine, &touch);
            int ni = organism_engine_step(normal->engine);
            int ri = organism_engine_step(rotated->engine);
            const uint16_t *np = organism_engine_buffer(normal->engine, ni);
            const uint16_t *rp = organism_engine_buffer(rotated->engine, ri);
            bool matches = true;
            for (int y = 0; y < TEST_HEIGHT && matches; y++) {
                for (int x = 0; x < TEST_WIDTH; x++) {
                    if (np[y * TEST_WIDTH + x] !=
                        rp[(TEST_HEIGHT - 1 - y) * TEST_WIDTH + TEST_WIDTH - 1 - x]) {
                        matches = false;
                        break;
                    }
                }
            }
            CHECK(matches);
        }
        fixture_free(normal);
        fixture_free(rotated);
    }

    fixture_t *direct = &(fixture_t){ 0 };
    CHECK(fixture_init_ex(direct, 0xD12EC7u, false, false));
    CHECK(organism_engine_step(direct->engine) == -1);
    enum { GUARD = 8 };
    unsigned char *raw[2] = { NULL, NULL };
    for (int i = 0; i < 2; i++) {
        raw[i] = malloc(TEST_PIXELS * sizeof(uint16_t) + GUARD);
        CHECK(raw[i] != NULL);
        if (raw[i] != NULL) {
            memset(raw[i] + TEST_PIXELS * sizeof(uint16_t), 0xA5, GUARD);
        }
    }
    for (int frame = 0; frame < 36 && raw[0] != NULL && raw[1] != NULL; frame++) {
        uint16_t *dst = (uint16_t *)(raw[frame % 2]);
        const uint16_t *src = frame == 0 ? NULL : (const uint16_t *)(raw[(frame - 1) % 2]);
        organism_visual_t visual = (organism_visual_t)(frame % ORGANISM_VISUAL_COUNT);
        organism_audio_t audio = audio_for_frame(frame);
        organism_engine_set_visual(direct->engine, visual);
        organism_engine_set_audio(direct->engine, &audio);
        organism_engine_set_touch(direct->engine, &none);
        organism_engine_step_into(direct->engine, dst, src);
        CHECK(count_nonzero(dst, TEST_PIXELS) > 100);
        for (int i = 0; i < GUARD; i++) {
            CHECK(raw[frame % 2][TEST_PIXELS * sizeof(uint16_t) + i] == 0xA5);
        }
    }
    free(raw[0]);
    free(raw[1]);
    fixture_free(direct);
}

static void test_live_params(void)
{
    for (int visual = ORGANISM_VISUAL_OSCILLOGRAM;
         visual < ORGANISM_VISUAL_COUNT; visual++) {
        fixture_t *quiet = &(fixture_t){ 0 };
        fixture_t *loud = &(fixture_t){ 0 };
        CHECK(fixture_init(quiet, 0x9000u + (uint32_t)visual));
        CHECK(fixture_init(loud, 0x9000u + (uint32_t)visual));
        organism_engine_set_visual(quiet->engine, (organism_visual_t)visual);
        organism_engine_set_visual(loud->engine, (organism_visual_t)visual);
        organism_params_t low = { 25, 100, 0 };
        organism_params_t high = { 400, 100, 0 };
        organism_engine_set_params(quiet->engine, &low);
        organism_engine_set_params(loud->engine, &high);

        uint64_t sums[2] = { 0, 0 };
        organism_touch_t none = { 0, 0, false };
        for (int frame = 0; frame < 20; frame++) {
            organism_audio_t audio = audio_for_frame(frame);
            organism_engine_set_audio(quiet->engine, &audio);
            organism_engine_set_audio(loud->engine, &audio);
            organism_engine_set_touch(quiet->engine, &none);
            organism_engine_set_touch(loud->engine, &none);
            int qi = organism_engine_step(quiet->engine);
            int li = organism_engine_step(loud->engine);
            sums[0] = (sums[0] ^ hash_pixels(
                organism_engine_buffer(quiet->engine, qi), TEST_PIXELS)) *
                1099511628211ull;
            sums[1] = (sums[1] ^ hash_pixels(
                organism_engine_buffer(loud->engine, li), TEST_PIXELS)) *
                1099511628211ull;
        }
        CHECK(sums[0] != sums[1]);
        fixture_free(quiet);
        fixture_free(loud);
    }

    fixture_t *clamped_low = &(fixture_t){ 0 };
    fixture_t *min_gain = &(fixture_t){ 0 };
    fixture_t *clamped_high = &(fixture_t){ 0 };
    fixture_t *max_gain = &(fixture_t){ 0 };
    CHECK(fixture_init(clamped_low, 0xABCDu));
    CHECK(fixture_init(min_gain, 0xABCDu));
    CHECK(fixture_init(clamped_high, 0xABCDu));
    CHECK(fixture_init(max_gain, 0xABCDu));
    organism_params_t invalid_low = { -100, -20, -1 };
    organism_params_t valid_low = { 25, 10, 0 };
    organism_params_t invalid_high = { 1000, 500, 200 };
    organism_params_t valid_high = { 400, 200, 95 };
    organism_engine_set_params(clamped_low->engine, &invalid_low);
    organism_engine_set_params(min_gain->engine, &valid_low);
    organism_engine_set_params(clamped_high->engine, &invalid_high);
    organism_engine_set_params(max_gain->engine, &valid_high);
    organism_touch_t none = { 0, 0, false };
    for (int frame = 0; frame < 12; frame++) {
        organism_audio_t audio = audio_for_frame(frame);
        organism_engine_set_audio(clamped_low->engine, &audio);
        organism_engine_set_audio(min_gain->engine, &audio);
        organism_engine_set_audio(clamped_high->engine, &audio);
        organism_engine_set_audio(max_gain->engine, &audio);
        organism_engine_set_touch(clamped_low->engine, &none);
        organism_engine_set_touch(min_gain->engine, &none);
        organism_engine_set_touch(clamped_high->engine, &none);
        organism_engine_set_touch(max_gain->engine, &none);
        int a = organism_engine_step(clamped_low->engine);
        int b = organism_engine_step(min_gain->engine);
        int c = organism_engine_step(clamped_high->engine);
        int d = organism_engine_step(max_gain->engine);
        CHECK(hash_pixels(organism_engine_buffer(clamped_low->engine, a),
                          TEST_PIXELS) ==
              hash_pixels(organism_engine_buffer(min_gain->engine, b),
                          TEST_PIXELS));
        CHECK(hash_pixels(organism_engine_buffer(clamped_high->engine, c),
                          TEST_PIXELS) ==
              hash_pixels(organism_engine_buffer(max_gain->engine, d),
                          TEST_PIXELS));
    }
    fixture_free(clamped_low);
    fixture_free(min_gain);
    fixture_free(clamped_high);
    fixture_free(max_gain);
}

/* SPECTRO is time-based: two 1/60 s frames render exactly what one classic
 * 1/30 s frame does (same input), for any speed; 2 is the default. */
static void test_time_based(void)
{
    for (int visual = 0; visual < ORGANISM_VISUAL_COUNT; visual++) {
        CHECK(organism_visual_time_based((organism_visual_t)visual) ==
              (visual == ORGANISM_VISUAL_SPECTROGRAM));
    }
    static const int speeds[] = { 100, 37, 10, 200 };
    for (size_t s = 0; s < sizeof(speeds) / sizeof(speeds[0]); s++) {
        fixture_t *fast = &(fixture_t){ 0 };
        fixture_t *classic = &(fixture_t){ 0 };
        fixture_t *preset = &(fixture_t){ 0 };
        CHECK(fixture_init(fast, 0x6000u));
        CHECK(fixture_init(classic, 0x6000u));
        CHECK(fixture_init(preset, 0x6000u));
        organism_params_t params = { 100, speeds[s], 60 };
        fixture_t *all[] = { fast, classic, preset };
        for (int i = 0; i < 3; i++) {
            organism_engine_set_visual(all[i]->engine,
                                       ORGANISM_VISUAL_SPECTROGRAM);
            organism_engine_set_params(all[i]->engine, &params);
        }
        organism_engine_set_half_ticks(fast->engine, 1);
        organism_engine_set_half_ticks(preset->engine, 2);
        organism_touch_t none = { 0, 0, false };
        for (int frame = 0; frame < 40; frame++) {
            /* Input changes per classic frame, as both see it. */
            organism_audio_t audio = audio_for_frame(frame);
            for (int i = 0; i < 3; i++) {
                organism_engine_set_audio(all[i]->engine, &audio);
                organism_engine_set_touch(all[i]->engine, &none);
            }
            (void)organism_engine_step(fast->engine);
            int f = organism_engine_step(fast->engine);
            int c = organism_engine_step(classic->engine);
            int p = organism_engine_step(preset->engine);
            const uint64_t classic_hash =
                hash_pixels(organism_engine_buffer(classic->engine, c), TEST_PIXELS);
            CHECK(hash_pixels(organism_engine_buffer(fast->engine, f),
                              TEST_PIXELS) == classic_hash);
            CHECK(hash_pixels(organism_engine_buffer(preset->engine, p),
                              TEST_PIXELS) == classic_hash);
        }
        fixture_free(fast);
        fixture_free(classic);
        fixture_free(preset);
    }
}

int main(void)
{
    test_create_validation();
    test_determinism_and_rotation();
    test_invalid_inputs();
    test_touch_reaction();
    test_all_visuals();
    test_visual_inputs();
    test_physical_rotation_and_direct_path();
    test_live_params();
    test_time_based();
    return test_report("test_organism");
}
