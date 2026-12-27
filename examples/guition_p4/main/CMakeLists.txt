set(fonts "../../common/fonts")
idf_component_register(SRCS "main.cpp" "view.cpp" "p4_audio.cpp" "p4_wifi.cpp" "p4_screen.cpp"
    "${fonts}/live_font_22.c" "${fonts}/live_font_36.c"
    INCLUDE_DIRS "." "${fonts}"
    PRIV_REQUIRES live_esp32 esp_wifi esp_netif esp_event esp_timer lwip nvs_flash esp_lcd
        esp_hw_support esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_usb_serial_jtag
        esp_codec_dev esp_lcd_st7701 esp_lcd_touch_gt911 lvgl esp_psram json)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
set(cjk_size 24)
set(cjk_bits 2)
include("${fonts}/Cjk.cmake")
if(NOT LIVE_CJK)
    message(FATAL_ERROR "The GUITION controls use Chinese text. Set -DLIVE_CJK=ON.")
endif()
