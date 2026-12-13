idf_component_register(SRCS "main.c" "web.c" "ui_stats.c" "ui_input.c"
                       INCLUDE_DIRS "."
                       REQUIRES board lcd power settings sysstats touch widgets wifi homeassistant esp_driver_gpio esp_timer esp_pm esp_http_server
                       EMBED_FILES "cosmic_cliffs.jpg")
