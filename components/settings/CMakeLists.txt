idf_component_register(SRCS "settings.c" "settings_core.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES nvs_flash esp_timer)
