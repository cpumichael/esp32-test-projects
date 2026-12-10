idf_component_register(SRCS "main.c" "web.c"
                       INCLUDE_DIRS "."
                       REQUIRES board lcd settings sysstats touch wifi homeassistant esp_driver_gpio esp_timer esp_pm esp_http_server
                       EMBED_FILES "cosmic_cliffs.jpg")
