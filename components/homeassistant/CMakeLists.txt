# The entity list lives at the repo root: ha_entities.json (git-ignored, the user's own)
# or, if that is missing, ha_entities.example.json. Run `./idf.sh <board> <app> reconfigure`
# after creating ha_entities.json so the build switches over.
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
if(EXISTS "${_root}/ha_entities.json")
    set(_entities "${_root}/ha_entities.json")
    set(_example 0)
else()
    set(_entities "${_root}/ha_entities.example.json")
    set(_example 1)
endif()

idf_component_register(SRCS "homeassistant.c" "ha_core.c"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls wifi
                       EMBED_TXTFILES "${_entities}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HA_ENTITIES_EXAMPLE=${_example})
    if(_example)
        message(WARNING "ha_entities.json not found: using ha_entities.example.json")
    endif()
endif()
