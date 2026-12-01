cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ${CMAKE_CURRENT_LIST_DIR}/../components/board
                         ${CMAKE_CURRENT_LIST_DIR}/../components/oled
                         ${CMAKE_CURRENT_LIST_DIR}/../components/wifi)
# Wi-Fi credentials live in ../secrets.defaults (git-ignored); see secrets.defaults.example.
set(SDKCONFIG_DEFAULTS ${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults)
if(EXISTS ${CMAKE_CURRENT_LIST_DIR}/../secrets.defaults)
    list(APPEND SDKCONFIG_DEFAULTS ${CMAKE_CURRENT_LIST_DIR}/../secrets.defaults)
else()
    message(WARNING "secrets.defaults not found: building without Wi-Fi credentials")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(pir_led)
