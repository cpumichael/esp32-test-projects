idf_component_register(SRCS "main.c" "web.c"
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES "index.html"
                       REQUIRES board wifi esp_driver_gpio esp_timer esp_http_server)
