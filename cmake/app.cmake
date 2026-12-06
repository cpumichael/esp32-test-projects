# Shared setup for every app. Include from the app's CMakeLists.txt before project():
#
#   set(APP_COMPONENTS board oled)   # shared components from ../components
#   set(APP_USES_SECRETS ON)         # optional: append ../secrets.defaults (Wi-Fi)
#   set(APP_USES_HA ON)              # optional: Home Assistant client (adds wifi, homeassistant, secrets)
#   include(${CMAKE_CURRENT_LIST_DIR}/../cmake/app.cmake)
#   project(my_app)
#
# The board profile comes from -DBOARD=<name> (idf.sh passes it), else $BOARD, else esp32s.
# Each board gets its own sdkconfig.<board>; use a separate build dir per board (idf.sh does).

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(APP_DIR "${CMAKE_SOURCE_DIR}")

if(NOT BOARD)
    if(DEFINED ENV{BOARD} AND NOT "$ENV{BOARD}" STREQUAL "")
        set(BOARD "$ENV{BOARD}")
    else()
        set(BOARD esp32s)
    endif()
endif()
set(BOARD "${BOARD}" CACHE STRING "Board profile name (directory under boards/)" FORCE)

set(BOARD_DEFAULTS "${REPO_ROOT}/boards/${BOARD}/board.defaults")
if(NOT EXISTS "${BOARD_DEFAULTS}")
    file(GLOB _boards RELATIVE "${REPO_ROOT}/boards" "${REPO_ROOT}/boards/*")
    message(FATAL_ERROR "Unknown board '${BOARD}'. Available: ${_boards}")
endif()
file(STRINGS "${BOARD_DEFAULTS}" _t REGEX "^CONFIG_IDF_TARGET=")
string(REGEX REPLACE "^CONFIG_IDF_TARGET=\"(.*)\"$" "\\1" BOARD_TARGET "${_t}")
if(NOT BOARD_TARGET)
    message(FATAL_ERROR "boards/${BOARD}/board.defaults has no CONFIG_IDF_TARGET")
endif()
# idf.py may have chosen a target on its own (e.g. the default esp32) before CMake runs.
if(DEFINED IDF_TARGET AND NOT "${IDF_TARGET}" STREQUAL "" AND NOT "${IDF_TARGET}" STREQUAL "${BOARD_TARGET}")
    message(FATAL_ERROR "Board '${BOARD}' needs target ${BOARD_TARGET}, but this build is configured for "
                        "'${IDF_TARGET}'. Use ./idf.sh (it passes the right target), or delete "
                        "${CMAKE_BINARY_DIR} and ${CMAKE_SOURCE_DIR}/sdkconfig.${BOARD}.")
endif()
set(IDF_TARGET "${BOARD_TARGET}")
message(STATUS "Board profile: ${BOARD} (target ${BOARD_TARGET})")

if(NOT SDKCONFIG)
    set(SDKCONFIG "${APP_DIR}/sdkconfig.${BOARD}")
endif()

# APP_USES_HA: Home Assistant client (components/homeassistant, needs Wi-Fi and the
# HA_URL/HA_TOKEN secrets; entities from ha_entities.json at the repo root).
if(APP_USES_HA)
    foreach(_c wifi homeassistant)
        if(NOT _c IN_LIST APP_COMPONENTS)
            list(APPEND APP_COMPONENTS ${_c})
        endif()
    endforeach()
    set(APP_USES_SECRETS ON)
endif()

# Later files override earlier ones: board -> app -> secrets.
set(SDKCONFIG_DEFAULTS "${BOARD_DEFAULTS}")
if(EXISTS "${APP_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${APP_DIR}/sdkconfig.defaults")
endif()
list(APPEND SDKCONFIG_DEFAULTS ${APP_SDKCONFIG_DEFAULTS})
if(APP_USES_SECRETS)
    if(EXISTS "${REPO_ROOT}/secrets.defaults")
        list(APPEND SDKCONFIG_DEFAULTS "${REPO_ROOT}/secrets.defaults")
    else()
        message(WARNING "secrets.defaults not found: building without Wi-Fi credentials")
    endif()
endif()

foreach(_c IN LISTS APP_COMPONENTS)
    if(NOT EXISTS "${REPO_ROOT}/components/${_c}")
        message(FATAL_ERROR "APP_COMPONENTS: no such component components/${_c}")
    endif()
    list(APPEND EXTRA_COMPONENT_DIRS "${REPO_ROOT}/components/${_c}")
endforeach()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
