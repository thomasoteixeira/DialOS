# ESP-IDF component inside an IDF project; plain static library on the host.
if(COMMAND idf_component_register)
    idf_component_register(SRCS "src/zp_core.c" INCLUDE_DIRS "include")
else()
    add_library(zprobe STATIC src/zp_core.c)
    target_include_directories(zprobe PUBLIC include)
endif()
