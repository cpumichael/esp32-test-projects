idf_component_register(SRCS "power.c"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_pm
                       PRIV_REQUIRES esp_timer esp_hw_support)
