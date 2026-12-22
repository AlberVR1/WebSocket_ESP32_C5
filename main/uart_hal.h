#pragma once

#include <stddef.h>
#include "esp_err.h"

typedef void (*uart_hal_line_callback_t)(const char *line, size_t length, void *context);

// Starts UART1 at 115200 8N1 on TX=GPIO23 and RX=GPIO24.
// The callback is invoked once for each line terminated by '\n'.
esp_err_t uart_hal_start(uart_hal_line_callback_t callback, void *context);
