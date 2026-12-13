/*
 * LVGL heap (LV_USE_CUSTOM_MALLOC): objects, styles and caches live in PSRAM,
 * leaving internal RAM for Wi-Fi, TLS and the DMA draw buffers. Falls back to
 * internal RAM if PSRAM is exhausted.
 */
#include "esp_heap_caps.h"
#include "lvgl.h"

#define CAPS_EXT (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define CAPS_ANY (MALLOC_CAP_8BIT)

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    LV_UNUSED(mem);
    LV_UNUSED(bytes);
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size)
{
    void *p = heap_caps_malloc(size, CAPS_EXT);
    return p ? p : heap_caps_malloc(size, CAPS_ANY);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    void *q = heap_caps_realloc(p, new_size, CAPS_EXT);
    return q ? q : heap_caps_realloc(p, new_size, CAPS_ANY);
}

void lv_free_core(void *p)
{
    heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon)
{
    multi_heap_info_t i;
    heap_caps_get_info(&i, CAPS_EXT);
    mon->total_size = i.total_free_bytes + i.total_allocated_bytes;
    mon->free_size = i.total_free_bytes;
    mon->free_biggest_size = i.largest_free_block;
    mon->used_cnt = i.allocated_blocks;
    mon->free_cnt = i.free_blocks;
    mon->used_pct = mon->total_size ? 100 - (uint8_t)((uint64_t)i.total_free_bytes * 100 / mon->total_size) : 0;
    mon->frag_pct = 0;
    mon->max_used = i.total_allocated_bytes;
}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}
