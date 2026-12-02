# Shared setup for every app. Include from the app's CMakeLists.txt before project():
#
#   set(APP_COMPONENTS board oled)   # shared components from ../components
#   set(APP_USES_SECRETS ON)         # optional: append ../secrets.defaults (Wi-Fi)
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
message(STATUS "Board profile: ${BOARD}")

set(SDKCONFIG "${APP_DIR}/sdkconfig.${BOARD}")

# Later files override earlier ones: board -> app -> secrets.
set(SDKCONFIG_DEFAULTS "${BOARD_DEFAULTS}")
if(EXISTS "${APP_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${APP_DIR}/sdkconfig.defaults")
endif()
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
