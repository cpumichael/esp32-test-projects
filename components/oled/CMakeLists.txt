idf_component_register(SRCS "oled.c" "font5x7.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board esp_driver_i2c esp_lcd esp_timer)
