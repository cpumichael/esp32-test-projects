idf_component_register(SRCS "sysstats.c" "sysstats_core.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_timer esp_hw_support)
