idf_component_register(
    SRCS "app_game_runtime.c" "music_net.c" "music_jpeg.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "private"
    REQUIRES examples_common
    PRIV_REQUIRES app_game raylib-lite-engine esp_mosaico_app_recovery
        esp_timer esp_new_jpeg nvs_flash
        esp_wifi esp_event esp_netif esp_http_client lwip mdns mbedtls
        esp_driver_gpio esp_hw_support esp_hal_wdt esp_phy esp_board_manager esp_lcd esp_lcd_co5300)
target_compile_definitions(${COMPONENT_LIB} PRIVATE RAYLIB_LITE_GAME_NATIVE=1)
