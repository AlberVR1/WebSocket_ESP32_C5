#pragma once

#include <stdint.h>

#include "esp_err.h"

/**
 * @brief RGB LED colors
 */
typedef enum {
    RGB_LED_OFF = 0,
    RGB_LED_RED,
    RGB_LED_GREEN,
    RGB_LED_BLUE,
    RGB_LED_YELLOW,
    RGB_LED_CYAN,
    RGB_LED_MAGENTA,
    RGB_LED_WHITE,
} rgb_led_color_t;

/*
 * WS2812/NeoPixel driver for the onboard addressable LED on GPIO27.
 *
 * The LED is controlled with RMT (not analog PWM). Brightness is applied by
 * scaling the RGB values before sending the WS2812 frame.
 */

// Initializes the RMT/WS2812 driver. Must be called once.
// Returns ESP_ERR_INVALID_ARG when the driver is disabled in Kconfig.
esp_err_t rgb_led_init(void);

// Sets a color with the default brightness (255).
esp_err_t rgb_led_set(rgb_led_color_t color);

// Sets a color and its brightness (0-255).
esp_err_t rgb_led_set_brightness(rgb_led_color_t color, uint8_t brightness);

// Sets an arbitrary RGB color with brightness 255.
esp_err_t rgb_led_set_rgb(uint8_t red, uint8_t green, uint8_t blue);

// Sets an arbitrary RGB color and its brightness (0-255).
esp_err_t rgb_led_set_rgb_brightness(uint8_t red, uint8_t green, uint8_t blue, uint8_t brightness);

// Turns the LED off.
esp_err_t rgb_led_off(void);

// Starts the R->G->B->R crossfade. Each transition lasts 5 seconds and the
// sequence repeats until a color command stops it. Brightness is 0-255.
esp_err_t rgb_led_start_sweep(uint8_t brightness);

// Stops the running color sweep, if any.
esp_err_t rgb_led_stop_sweep(void);

// Returns a human-readable name for a color, useful for logs.
const char *rgb_led_color_name(rgb_led_color_t color);