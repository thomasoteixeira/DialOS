# ESP-IDF component when built inside an IDF project; plain static library on the host.
if(COMMAND idf_component_register)
    idf_component_register(SRCS "src/dialink.c" INCLUDE_DIRS "include")
else()
    add_library(dialink STATIC src/dialink.c)
    target_include_directories(dialink PUBLIC include)
endif()
