set(sources "wifi.c")
if(CONFIG_WIFI_RUNTIME_SETUP)
    set(sources "manager.c" "credentials.c" "portal.c")
    set(page "setup.html")
endif()
idf_component_register(SRCS ${sources} "roam.c" "setup_core.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES board esp_wifi esp_netif esp_event nvs_flash esp_http_server esp_timer esp_pm esp_hw_support
                       EMBED_TXTFILES ${page})
