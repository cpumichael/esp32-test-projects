idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES board lcd touch esp_driver_gpio esp_timer)
