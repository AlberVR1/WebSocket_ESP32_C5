#include "uart_hal.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define UART_HAL_PORT       UART_NUM_1
#define UART_HAL_TX_GPIO    23
#define UART_HAL_RX_GPIO    24
#define UART_HAL_BAUD_RATE  115200
#define UART_HAL_LINE_MAX   256
#define UART_HAL_READ_SIZE  128

static const char *TAG = "uart_hal";
static uart_hal_line_callback_t s_line_callback;
static void *s_callback_context;

static void uart_receive_task(void *argument)
{
    uint8_t input[UART_HAL_READ_SIZE];
    char line[UART_HAL_LINE_MAX];
    size_t line_length = 0;
    bool discard_until_newline = false;

    while (true) {
        int count = uart_read_bytes(UART_HAL_PORT, input, sizeof(input), pdMS_TO_TICKS(100));
        for (int i = 0; i < count; ++i) {
            char ch = (char)input[i];
            if (ch == '\n') {
                if (!discard_until_newline) {
                    if (line_length > 0 && line[line_length - 1] == '\r') {
                        --line_length;
                    }
                    if (s_line_callback != NULL) {
                        s_line_callback(line, line_length, s_callback_context);
                    }
                } else {
                    ESP_LOGW(TAG, "Discarded oversized UART line");
                }
                line_length = 0;
                discard_until_newline = false;
                continue;
            }

            if (!discard_until_newline) {
                if (line_length < sizeof(line)) {
                    line[line_length++] = ch;
                } else {
                    // Drop the entire oversized frame so its tail is not mistaken for a line.
                    line_length = 0;
                    discard_until_newline = true;
                }
            }
        }
    }
}

esp_err_t uart_hal_start(uart_hal_line_callback_t callback, void *context)
{
    if (callback == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    s_line_callback = callback;
    s_callback_context = context;

    const uart_config_t config = {
        .baud_rate = UART_HAL_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(UART_HAL_PORT, &config);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_set_pin(UART_HAL_PORT, UART_HAL_TX_GPIO, UART_HAL_RX_GPIO,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        return err;
    }
    err = uart_driver_install(UART_HAL_PORT, 2048, 0, 0, NULL, 0);
    if (err != ESP_OK) {
        return err;
    }

    if (xTaskCreate(uart_receive_task, "uart_rx", 3072, NULL, 10, NULL) != pdPASS) {
        uart_driver_delete(UART_HAL_PORT);
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "UART1 ready: RX=GPIO%d, TX=GPIO%d, %d baud 8N1",
             UART_HAL_RX_GPIO, UART_HAL_TX_GPIO, UART_HAL_BAUD_RATE);
    return ESP_OK;
}

esp_err_t uart_hal_write_line(const char *line, size_t length)
{
    if (line == NULL || length == 0 || length > 127) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t output[128];
    for (size_t i = 0; i < length; ++i) {
        if (line[i] == '\n' || line[i] == '\r') {
            return ESP_ERR_INVALID_ARG;
        }
    }
    memcpy(output, line, length);
    output[length] = '\n';

    int written = uart_write_bytes(UART_HAL_PORT, output, length + 1);
    return written == (int)(length + 1) ? ESP_OK : ESP_FAIL;
}
