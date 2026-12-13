cmake_minimum_required(VERSION 3.22)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components")
# Offline builds (no component registry): point DIALOS_EXTRA_COMPONENTS at local
# checkouts (lvgl, esp-protocols/components/mdns, ...), separated by ';'.
if(DEFINED ENV{DIALOS_EXTRA_COMPONENTS})
    list(APPEND EXTRA_COMPONENT_DIRS $ENV{DIALOS_EXTRA_COMPONENTS})
endif()
# Version: CI passes DIALOS_VERSION (from the VERSION file); local builds say -dev.
if(DEFINED ENV{DIALOS_VERSION})
    set(PROJECT_VER "$ENV{DIALOS_VERSION}")
else()
    file(STRINGS "${CMAKE_CURRENT_LIST_DIR}/../../VERSION" _ver LIMIT_COUNT 1)
    set(PROJECT_VER "${_ver}-dev")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dialos-s3)
