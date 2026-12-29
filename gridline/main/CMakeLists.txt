idf_component_register(SRCS "main.c" "board.c" "bt.c" "es8388.c" "audio.c" "console.c" "lcd.c"
                       INCLUDE_DIRS "."
                       REQUIRES linecore bt esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_driver_uart esp_timer nvs_flash vfs)
