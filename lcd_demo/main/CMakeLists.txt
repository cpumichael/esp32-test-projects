idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES board lcd touch esp_driver_gpio esp_timer
                       EMBED_FILES "cosmic_cliffs.jpg")
if(LCD_DEMO_FRAMEBUFFER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE LCD_DEMO_FRAMEBUFFER=1)
endif()
