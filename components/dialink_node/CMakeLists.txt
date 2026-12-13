idf_component_register(SRCS "src/dialink_node.c"
                       INCLUDE_DIRS "include"
                       REQUIRES dialink
                       PRIV_REQUIRES esp_timer esp_system esp_hw_support log)
