#include <stdint.h>

#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "led_strip_encoder.h"
#include "rgb_led.h"

#ifndef CONFIG_ESP_RGB_LED_ENABLE
#define CONFIG_ESP_RGB_LED_ENABLE 1
#endif

#define RGB_LED_GPIO ((gpio_num_t)CONFIG_ESP_RGB_LED_GPIO)
#define RGB_LED_NUM_LEDS CONFIG_ESP_RGB_LED_NUM_LEDS
#define RGB_LED_RESOLUTION_HZ 10000000

static const char *TAG = "rgb_led";

static rmt_channel_handle_t s_tx_channel = NULL;
static rmt_encoder_handle_t s_encoder = NULL;
static SemaphoreHandle_t s_mutex = NULL;
static SemaphoreHandle_t s_sweep_done = NULL;
static TaskHandle_t s_sweep_task = NULL;
static volatile bool s_sweep_stop = false;
static volatile bool s_sweep_active = false;
static uint8_t s_sweep_brightness = 255;
static bool s_initialized = false;

/**
 * @brief Cleanup resources used by the RGB LED driver
 * 
 * @note This function is called internally when initialization fails
 * or when the driver is no longer needed.
 */
static void rgb_led_cleanup(void)
{
    if (s_sweep_active) {
        s_sweep_stop = true;
        if (s_sweep_done != NULL) {
            xSemaphoreTake(s_sweep_done, pdMS_TO_TICKS(1000));
        }
    }
    if (s_sweep_done != NULL) {
        vSemaphoreDelete(s_sweep_done);
        s_sweep_done = NULL;
    }
    if (s_encoder != NULL) {
        rmt_del_encoder(s_encoder);
        s_encoder = NULL;
    }
    if (s_tx_channel != NULL) {
        rmt_del_channel(s_tx_channel);
        s_tx_channel = NULL;
    }
    if (s_mutex != NULL) {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
    }
    s_initialized = false;
}

/**
 * @brief Initialize the RGB LED driver
 * 
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function must be called before using any other RGB LED functions.
 */
esp_err_t rgb_led_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    if (!CONFIG_ESP_RGB_LED_ENABLE) {
        return ESP_ERR_INVALID_ARG;
    }

    s_mutex = xSemaphoreCreateMutex();
    if (s_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create WS2812 mutex");
        return ESP_ERR_NO_MEM;
    }

    s_sweep_done = xSemaphoreCreateBinary();
    if (s_sweep_done == NULL) {
        ESP_LOGE(TAG, "Failed to create sweep semaphore");
        rgb_led_cleanup();
        return ESP_ERR_NO_MEM;
    }

    rmt_tx_channel_config_t tx_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .gpio_num = RGB_LED_GPIO,
        .mem_block_symbols = 64,
        .resolution_hz = RGB_LED_RESOLUTION_HZ,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&tx_config, &s_tx_channel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create RMT TX channel: %s", esp_err_to_name(err));
        rgb_led_cleanup();
        return err;
    }

    led_strip_encoder_config_t encoder_config = {
        .resolution = RGB_LED_RESOLUTION_HZ,
    };
    err = rmt_new_led_strip_encoder(&encoder_config, &s_encoder);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create WS2812 encoder: %s", esp_err_to_name(err));
        rgb_led_cleanup();
        return err;
    }

    err = rmt_enable(s_tx_channel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable RMT TX channel: %s", esp_err_to_name(err));
        rgb_led_cleanup();
        return err;
    }

    s_initialized = true;
    ESP_LOGI(TAG, "WS2812 ready: GPIO%d, %d LED(s), GRB, 800 kHz",
             CONFIG_ESP_RGB_LED_GPIO, RGB_LED_NUM_LEDS);
    return ESP_OK;
}

/**
 * @brief Apply color values to the RGB LEDs
 * 
 * @param red Red component (0-255)
 * @param green Green component (0-255)
 * @param blue Blue component (0-255)
 * @param brightness Brightness factor (0-255)
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function is called internally by other RGB LED functions
 * to set the color and brightness.
 */
static esp_err_t rgb_led_apply(uint8_t red, uint8_t green, uint8_t blue, uint8_t brightness)
{
    if (!s_initialized || s_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t pixels[RGB_LED_NUM_LEDS * 3];
    for (int i = 0; i < RGB_LED_NUM_LEDS; ++i) {
        pixels[i * 3 + 0] = (uint8_t)(((uint32_t)green * brightness) / 255u);
        pixels[i * 3 + 1] = (uint8_t)(((uint32_t)red * brightness) / 255u);
        pixels[i * 3 + 2] = (uint8_t)(((uint32_t)blue * brightness) / 255u);
    }

    rmt_transmit_config_t tx_config = {
        .loop_count = 0,
    };
    esp_err_t err = rmt_transmit(s_tx_channel, s_encoder, pixels, sizeof(pixels), &tx_config);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_tx_channel, portMAX_DELAY);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to transmit WS2812 data: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(s_mutex);
    return err;
}

/**
 * @brief Configuration for RGB LED sweeping animation
 * 
 * @note This configuration defines the timing for the sweeping effect. the calculation
 * of steps and transition time is based on these constants.
 * the formula for the number of steps is:
 * steps = RGB_LED_SWEEP_TRANSITION_MS / RGB_LED_SWEEP_STEP_MS
 */
#define RGB_LED_SWEEP_STEP_MS 50            // Time in milliseconds for each step of the sweep
#define RGB_LED_SWEEP_TRANSITION_MS 5000    // Total time in milliseconds for a full color transition cycle

/**
 * @brief Task to handle RGB LED sweeping animation
 * 
 * @param arg Unused parameter
 * @note This task runs in a loop, updating the LED colors
 * to create a smooth transition effect.
 */
static void rgb_led_sweep_task(void *arg)
{
    const uint32_t steps = RGB_LED_SWEEP_TRANSITION_MS / RGB_LED_SWEEP_STEP_MS;

    for (;;) {
        for (int phase = 0; phase < 3; ++phase) {
            for (uint32_t step = 0; step < steps; ++step) {
                if (s_sweep_stop) {
                    goto sweep_done;
                }

                const float t = (float)step / (float)steps;
                uint8_t red = 0;
                uint8_t green = 0;
                uint8_t blue = 0;

                if (phase == 0) {
                    red = (uint8_t)(255.0f * (1.0f - t));
                    green = (uint8_t)(255.0f * t);
                } else if (phase == 1) {
                    green = (uint8_t)(255.0f * (1.0f - t));
                    blue = (uint8_t)(255.0f * t);
                } else {
                    blue = (uint8_t)(255.0f * (1.0f - t));
                    red = (uint8_t)(255.0f * t);
                }

                esp_err_t err = rgb_led_apply(red, green, blue, s_sweep_brightness);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "Sweep transmit failed: %s", esp_err_to_name(err));
                }
                vTaskDelay(pdMS_TO_TICKS(RGB_LED_SWEEP_STEP_MS));
            }
        }
    }

sweep_done:
    s_sweep_active = false;
    s_sweep_task = NULL;
    if (s_sweep_done != NULL) {
        xSemaphoreGive(s_sweep_done);
    }
    vTaskDelete(NULL);
}

/**
 * @brief Start the RGB LED sweeping animation
 * 
 * @param brightness Brightness factor (0-255)
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function starts a FreeRTOS task that handles the sweeping animation.
 * If a sweep is already active, it will stop the current sweep before starting a new one.
 */
esp_err_t rgb_led_start_sweep(uint8_t brightness)
{
    if (!s_initialized || s_mutex == NULL || s_sweep_done == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (s_sweep_active) {
        s_sweep_stop = true;
        if (xSemaphoreTake(s_sweep_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
    } else {
        xSemaphoreTake(s_sweep_done, 0);
    }

    s_sweep_brightness = brightness;
    s_sweep_stop = false;
    s_sweep_active = true;

    if (xTaskCreate(rgb_led_sweep_task, "rgb_sweep", 4096, NULL, 10, &s_sweep_task) != pdPASS) {
        s_sweep_active = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief Stop the RGB LED sweeping animation
 * 
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function signals the sweep task to stop and waits for it to finish.
 * If no sweep is active, it returns immediately.
 */
esp_err_t rgb_led_stop_sweep(void)
{
    if (!s_sweep_active) {
        return ESP_OK;
    }

    s_sweep_stop = true;
    if (xSemaphoreTake(s_sweep_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

/**
 * @brief Set the RGB LED color with a specific brightness
 * 
 * @param red Red component (0-255)
 * @param green Green component (0-255)
 * @param blue Blue component (0-255)
 * @param brightness Brightness factor (0-255)
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function applies the specified color and brightness to all LEDs.
 */
esp_err_t rgb_led_set_rgb_brightness(uint8_t red, uint8_t green, uint8_t blue, uint8_t brightness)
{
    return rgb_led_apply(red, green, blue, brightness);
}

/**
 * @brief Set the RGB LED color without specifying brightness
 * 
 * @param red Red component (0-255)
 * @param green Green component (0-255)
 * @param blue Blue component (0-255)
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function sets the RGB LED color to the specified values with
 * maximum brightness.
 */
esp_err_t rgb_led_set_rgb(uint8_t red, uint8_t green, uint8_t blue)
{
    return rgb_led_set_rgb_brightness(red, green, blue, 255);
}

/**
 * @brief Set the brightness of a specific RGB LED color
 * 
 * @param color The RGB LED color
 * @param brightness The brightness factor (0-255)
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function sets the brightness of the specified color.
 */
esp_err_t rgb_led_set_brightness(rgb_led_color_t color, uint8_t brightness)
{
    uint8_t red = 0;
    uint8_t green = 0;
    uint8_t blue = 0;

    switch (color) {
    case RGB_LED_OFF:
        red = 0;
        green = 0;
        blue = 0;
        break;
    case RGB_LED_RED:
        red = 255;
        break;
    case RGB_LED_GREEN:
        green = 255;
        break;
    case RGB_LED_BLUE:
        blue = 255;
        break;
    case RGB_LED_YELLOW:
        red = 255;
        green = 255;
        break;
    case RGB_LED_CYAN:
        green = 255;
        blue = 255;
        break;
    case RGB_LED_MAGENTA:
        red = 255;
        blue = 255;
        break;
    case RGB_LED_WHITE:
        red = 255;
        green = 255;
        blue = 255;
        break;
    default:
        return ESP_ERR_INVALID_ARG;
    }

    return rgb_led_apply(red, green, blue, brightness);
}

/**
 * @brief Set the RGB LED color to a specific value
 * 
 * @param color The RGB LED color
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function sets the RGB LED color to the specified value with maximum brightness.
 */
esp_err_t rgb_led_set(rgb_led_color_t color)
{
    return rgb_led_set_brightness(color, 255);
}

/**
 * @brief Turn off the RGB LED
 * 
 * @return ESP_OK on success, otherwise an error code
 * 
 * @note This function sets the RGB LED color to off with maximum brightness.
 */
esp_err_t rgb_led_off(void)
{
    return rgb_led_set_rgb_brightness(0, 0, 0, 255);
}

/**
 * @brief Get the name of an RGB LED color
 * 
 * @param color The RGB LED color
 * @return A string representing the color name
 * 
 * @note This function returns a human-readable name for the specified RGB LED color.
 */
const char *rgb_led_color_name(rgb_led_color_t color)
{
    switch (color) {
    case RGB_LED_OFF: return "OFF";
    case RGB_LED_RED: return "RED";
    case RGB_LED_GREEN: return "GREEN";
    case RGB_LED_BLUE: return "BLUE";
    case RGB_LED_YELLOW: return "YELLOW";
    case RGB_LED_CYAN: return "CYAN";
    case RGB_LED_MAGENTA: return "MAGENTA";
    case RGB_LED_WHITE: return "WHITE";
    default: return "UNKNOWN";
    }
}
