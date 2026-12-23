# Host renderer: draws DialOS screens with the real LVGL and the real UI code
# into PNGs (tools/sim/out), to check layouts without the device.
#   cmake -S tools/sim -B /tmp/sim && cmake --build /tmp/sim -j && /tmp/sim/dialsim <scene>
cmake_minimum_required(VERSION 3.16)
project(dialsim C)
set(LVGL_DIR /opt/esp/extra/lvgl CACHE PATH "LVGL source")
set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
file(GLOB_RECURSE LVGL_SRC ${LVGL_DIR}/src/*.c)
add_library(lvgl STATIC ${LVGL_SRC})
target_include_directories(lvgl PUBLIC ${LVGL_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE LV_LVGL_H_INCLUDE_SIMPLE)
file(GLOB FONTS ${ROOT}/components/dial_ui/fonts/*.c)
set(MAIN ${ROOT}/firmware/dialos-s3/main)
add_executable(dialsim sim.c casa_stubs.c ${FONTS} ${MAIN}/ui_ring.c ${MAIN}/casa_ring.c ${MAIN}/app_casa.c ${MAIN}/sheets.c ${MAIN}/alerts.c)
target_include_directories(dialsim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/stub ${ROOT}/components/dial_ui/include
                           ${ROOT}/firmware/dialos-s3/main ${ROOT}/components/dialink/include)
target_link_libraries(dialsim lvgl m)
