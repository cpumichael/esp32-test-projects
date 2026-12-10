idf_component_register(SRCS "lcd.c"
                       INCLUDE_DIRS "include"
                       REQUIRES font
                       PRIV_REQUIRES board esp_lcd esp_driver_spi esp_driver_gpio esp_driver_ledc esp_timer)
