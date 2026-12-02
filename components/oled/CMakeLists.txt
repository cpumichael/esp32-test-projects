idf_component_register(SRCS "oled.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board font esp_driver_i2c esp_lcd esp_timer)
