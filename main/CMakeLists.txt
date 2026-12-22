idf_component_register(SRCS "softap_example_main.c" "uart_hal.c"
                    PRIV_REQUIRES esp_wifi nvs_flash esp_http_server esp_driver_uart
                    INCLUDE_DIRS ".")
