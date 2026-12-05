idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES board oled esp_adc esp_driver_gpio nvs_flash)
