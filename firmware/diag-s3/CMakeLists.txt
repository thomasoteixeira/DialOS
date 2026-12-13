cmake_minimum_required(VERSION 3.22)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/dialink" "${CMAKE_CURRENT_LIST_DIR}/../../components/dialink_node")
# Offline builds (no component registry): point DIALOS_EXTRA_COMPONENTS at local
# checkouts of espressif/esp-usb and espressif/esp-protocols, separated by ';'.
if(DEFINED ENV{DIALOS_EXTRA_COMPONENTS})
    list(APPEND EXTRA_COMPONENT_DIRS $ENV{DIALOS_EXTRA_COMPONENTS})
endif()
# Version shown in the web UI and checked by OTA: CI passes the git tag.
if(DEFINED ENV{DIALOS_VERSION})
    set(PROJECT_VER "$ENV{DIALOS_VERSION}")
else()
    set(PROJECT_VER "0.1.0-dev")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(dialos-diag-s3)
