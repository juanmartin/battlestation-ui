/*
 * LVGL custom stdlib allocator (CONFIG_LV_USE_CUSTOM_MALLOC): the LVGL heap
 * lives in PSRAM.
 *
 * With CONFIG_SPIRAM_USE_CAPS_ALLOC plain malloc() never returns PSRAM, so the
 * CLIB allocator put every LVGL object, style and draw layer in the same
 * ~120 KB of internal SRAM that esp_hosted, lwIP, the HTTP/WebSocket clients
 * and cJSON depend on (and esp_hosted asserts on allocation failure).
 *
 * Nothing allocated here is handed to DMA: the display framebuffers and the
 * adapter's draw/rotation buffers come from heap_caps_* in esp_lvgl_adapter,
 * PPA/DMA2D drawing is off, and LVGL renders with the CPU (SW draw units).
 * Internal RAM is only a fallback when PSRAM is exhausted.
 *
 * Signatures follow managed_components/lvgl__lvgl/src/stdlib/clib/
 * lv_mem_core_clib.c and src/stdlib/lv_mem.h. LVGL's lv_malloc()/lv_free()/
 * lv_realloc() wrappers already handle size 0 and the static zero_mem block,
 * but lv_realloc() can pass NULL here.
 */
#include <stdatomic.h>
#include <stddef.h>

#include "esp_heap_caps.h"
#include "lvgl.h" /* src/stdlib/lv_mem.h: lv_mem_monitor_t and the _core prototypes */

#include "diag_probe.h"

#if LV_USE_STDLIB_MALLOC != LV_STDLIB_CUSTOM
#error "lv_mem_psram.c needs CONFIG_LV_USE_CUSTOM_MALLOC=y"
#endif

#define LV_MEM_PSRAM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define LV_MEM_INTERNAL_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

/* Bytes currently held by LVGL, as heap_caps_get_allocated_size() reports them
 * (block size, so slightly above the requested sizes). */
static atomic_size_t s_in_use;

static void track_alloc(void *p)
{
    if (p != NULL) {
        atomic_fetch_add_explicit(&s_in_use, heap_caps_get_allocated_size(p),
                                  memory_order_relaxed);
    }
}

static void track_free(size_t size)
{
    atomic_fetch_sub_explicit(&s_in_use, size, memory_order_relaxed);
}

size_t lv_mem_psram_in_use(void)
{
    return atomic_load_explicit(&s_in_use, memory_order_relaxed);
}

void lv_mem_init(void)
{
    return; /* Nothing to init: heap_caps owns the memory. */
}

void lv_mem_deinit(void)
{
    return; /* Nothing to deinit. */
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    /* Not supported. */
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    /* Not supported. */
    LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, LV_MEM_PSRAM_CAPS);
    if (p == NULL) {
        p = heap_caps_malloc(size, LV_MEM_INTERNAL_CAPS);
    }
    track_alloc(p);
    return p;
}

void *lv_realloc_core(void *p, size_t new_size)
{
    /* heap_caps_get_allocated_size() asserts on NULL. */
    size_t old_size = p != NULL ? heap_caps_get_allocated_size(p) : 0;

    void *n = heap_caps_realloc(p, new_size, LV_MEM_PSRAM_CAPS);
    if (n == NULL) {
        /* On failure heap_caps_realloc() leaves p untouched and owned by the
         * caller, so the internal fallback can retry with it. */
        n = heap_caps_realloc(p, new_size, LV_MEM_INTERNAL_CAPS);
    }
    if (n == NULL) {
        return NULL;
    }

    track_free(old_size);
    track_alloc(n);
    return n;
}

void lv_free_core(void *p)
{
    if (p == NULL) {
        return;
    }
    track_free(heap_caps_get_allocated_size(p));
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    /* lv_mem_monitor() zeroes the struct first. Report LVGL's bytes against
     * what PSRAM still has free; peak, fragmentation and block counts are not
     * tracked. */
    size_t used = lv_mem_psram_in_use();
    size_t free_size = heap_caps_get_free_size(LV_MEM_PSRAM_CAPS);
    size_t total = used + free_size;

    mon_p->total_size = total;
    mon_p->free_size = free_size;
    mon_p->free_biggest_size = heap_caps_get_largest_free_block(LV_MEM_PSRAM_CAPS);
    mon_p->used_pct = total > 0 ? (uint8_t)((used * 100u) / total) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return heap_caps_check_integrity(LV_MEM_PSRAM_CAPS, false) ? LV_RESULT_OK
                                                               : LV_RESULT_INVALID;
}
