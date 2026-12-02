cmake_minimum_required(VERSION 3.16)
set(APP_COMPONENTS board font oled wifi)
set(APP_USES_SECRETS ON)   # Wi-Fi credentials from ../secrets.defaults
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/app.cmake)
project(pir_led)
