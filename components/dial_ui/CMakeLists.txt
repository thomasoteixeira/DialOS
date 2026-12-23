idf_component_register(
    SRCS "src/dial_ui.c" "src/lv_mem_psram.c" "src/knob_dyn.c"
         "fonts/dial_font_16.c" "fonts/dial_font_20.c" "fonts/dial_font_28.c"
         "fonts/dial_font_56.c" "fonts/dial_font_clock.c" "fonts/dial_icons_64.c" "fonts/dial_icons_56.c" "fonts/dial_icons_22.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl dial_bsp
    PRIV_REQUIRES esp_timer esp_psram heap log)

# LVGL calls the custom allocator (LV_USE_CUSTOM_MALLOC) but is linked after this
# component: keep its symbols so the linker finds them.
foreach(sym lv_mem_init lv_mem_deinit lv_mem_add_pool lv_mem_remove_pool lv_malloc_core
            lv_realloc_core lv_free_core lv_mem_monitor_core lv_mem_test_core)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${sym}")
endforeach()
