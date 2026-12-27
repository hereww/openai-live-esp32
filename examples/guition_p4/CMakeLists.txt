cmake_minimum_required(VERSION 3.20)
set(EXTRA_COMPONENT_DIRS "../../components/live" "../../components/live_esp32"
    "../../components/live_peer" "$ENV{LIVE_PEER_DEPS_DIR}/mbedtls")
set(COMPONENTS main)
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults" "wifi.defaults")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(guition_live)
if(NOT IDF_TARGET STREQUAL "esp32p4" OR NOT CONFIG_ESP32P4_SELECTS_REV_LESS_V3
   OR NOT CONFIG_ESP32P4_REV_MIN_100)
    message(FATAL_ERROR "The GUITION example is built for ESP32-P4 v1.x.")
endif()
