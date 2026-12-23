idf_component_register(SRCS "led_strip_encoder.c" "rgb_led.c" "softap_example_main.c" "uart_hal.c"
                    PRIV_REQUIRES esp_wifi nvs_flash esp_http_server esp_driver_uart esp_driver_rmt esp_driver_gpio
                    INCLUDE_DIRS ".")
