idf_component_register(SRCS "page_manager.cpp" "lv_font_roboto_72.c" "lv_font_misans_14.c" "ui/clock_page.cpp" "ui/settings_page.cpp" "adc_shared.cpp" "battery.cpp" "main.cpp" "lgfx.cpp" "display.cpp" "buzzer.cpp" "hall.cpp" "ip5306.cpp" "sd_card.cpp" "ui.cpp" "wifi_manager.cpp" "kdeconnect_manager.cpp"
                       PRIV_REQUIRES spi_flash esp_psram esp_adc esp_driver_ledc esp_driver_sdspi esp_driver_uart fatfs lovyangfx lvgl__lvgl esp_wifi esp_netif nvs_flash mbedtls
                       INCLUDE_DIRS ".")
