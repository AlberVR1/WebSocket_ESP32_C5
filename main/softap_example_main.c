/*  WiFi softAP Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.

   @brief This example code creates a WiFi softAP and starts a web server
   that serves an HTML page displaying the latest UART frame received.
   The UART frames are expected to be terminated by a newline character.
   The web page is accessible at http://192.168.4.1

   @note The example uses the ESP32-C5's WiFi capabilities to create
   a softAP (software access point) and an HTTP server. It listens for
   UART frames, processes them, and serves the latest frame on a web page.
   The web page is dynamically generated and includes HTML escaping to
   prevent XSS attacks.

*/
#include <string.h>
#include <stdlib.h>
#include "freertos/portmacro.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "uart_hal.h"

#include "lwip/err.h"
#include "lwip/sys.h"

/* The examples use WiFi configuration that you can set via project configuration menu.

   If you'd rather not, just change the below entries to strings with
   the config you want - ie #define EXAMPLE_WIFI_SSID "mywifissid"
*/
#define EXAMPLE_ESP_WIFI_SSID      CONFIG_ESP_WIFI_SSID
#define EXAMPLE_ESP_WIFI_PASS      CONFIG_ESP_WIFI_PASSWORD
#define EXAMPLE_ESP_WIFI_CHANNEL   CONFIG_ESP_WIFI_CHANNEL
#define EXAMPLE_MAX_STA_CONN       CONFIG_ESP_MAX_STA_CONN

#if CONFIG_ESP_GTK_REKEYING_ENABLE
#define EXAMPLE_GTK_REKEY_INTERVAL CONFIG_ESP_GTK_REKEY_INTERVAL
#else
#define EXAMPLE_GTK_REKEY_INTERVAL 0
#endif

static const char *TAG = "wifi softAP";

// Texto de prueba que luego se podrá sustituir por los datos recibidos por UART.
static char page_text[257] = "Esperando una trama UART terminada en salto de línea...";
static portMUX_TYPE page_text_mux = portMUX_INITIALIZER_UNLOCKED;
static httpd_handle_t web_server;

/**
 * @brief  Structure for pending WebSocket messages
 */
typedef struct {
    size_t length;
    char text[sizeof(page_text)];
} ws_pending_message_t;

/**
 * @brief  Work function for sending WebSocket messages
 * @param  argument Pointer to the pending message
 */
static void websocket_send_work(void *argument)
{
    ws_pending_message_t *message = argument;
    int client_fds[CONFIG_ESP_MAX_STA_CONN + 2];
    size_t client_count = sizeof(client_fds) / sizeof(client_fds[0]);

    if (httpd_get_client_list(web_server, &client_count, client_fds) == ESP_OK) {
        httpd_ws_frame_t frame = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)message->text,
            .len = message->length,
        };
        for (size_t i = 0; i < client_count; ++i) {
            if (httpd_ws_get_fd_info(web_server, client_fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET) {
                // This work already runs in the HTTP server task. Use its direct
                // frame-send API here; the synchronous API would wait on this
                // same task and deadlock the server's control queue.
                // esp_err_t err = httpd_ws_send_data(web_server, client_fds[i], &frame); // Do not use this,
                // it queues work on the same task and deadlocks.
                esp_err_t err = httpd_ws_send_frame_async(web_server, client_fds[i], &frame);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "WebSocket send failed for fd %d: %s",
                             client_fds[i], esp_err_to_name(err));
                }
            }
        }
    }
    free(message);
}

/**
 * @brief  Callback function for handling received UART lines
 * @param  line    Pointer to the received line
 * @param  length  Length of the received line
 * @param  context Context pointer
 */
static void uart_line_callback(const char *line, size_t length, void *context)
{
    (void)context;
    if (length >= sizeof(page_text)) {
        length = sizeof(page_text) - 1;
    }

    portENTER_CRITICAL(&page_text_mux);
    memcpy(page_text, line, length);
    page_text[length] = '\0';
    portEXIT_CRITICAL(&page_text_mux);

    ESP_LOGI(TAG, "UART frame received (%u bytes)", (unsigned)length);

    if (web_server != NULL) {
        ws_pending_message_t *message = malloc(sizeof(*message));
        if (message != NULL) {
            message->length = length;
            memcpy(message->text, line, length);
            message->text[length] = '\0';
            esp_err_t err = httpd_queue_work(web_server, websocket_send_work, message);
            if (err != ESP_OK) {
                free(message);
                ESP_LOGW(TAG, "Could not queue UART frame for WebSocket: %s", esp_err_to_name(err));
            }
        } else {
            ESP_LOGW(TAG, "No memory to queue UART frame for WebSocket");
        }
    }
}

/**
 * @brief  Escape HTML characters in a string
 * @param  output      Buffer to store the escaped string
 * @param  output_size Size of the output buffer
 * @param  input       String to escape
 * @return              Number of characters written to the output buffer
 */
static size_t html_escape(char *output, size_t output_size, const char *input)
{
    size_t used = 0;
    for (const char *p = input; *p != '\0'; ++p) {
        const char *replacement = NULL;
        switch (*p) {
        case '&': replacement = "&amp;"; break;
        case '<': replacement = "&lt;"; break;
        case '>': replacement = "&gt;"; break;
        case '\"': replacement = "&quot;"; break;
        case '\'': replacement = "&#39;"; break;
        default:
            if (used + 1 < output_size) {
                output[used++] = *p;
            }
            continue;
        }

        size_t replacement_length = strlen(replacement);
        if (used + replacement_length >= output_size) {
            break;
        }
        memcpy(output + used, replacement, replacement_length);
        used += replacement_length;
    }
    output[used] = '\0';
    return used;
}

/**
 * @brief  URI handler for GET /uri
 * @note  This handler responds with an HTML page containing the text in page_text.
 */
static esp_err_t root_get_handler(httpd_req_t *req)
{
    static const char page_start[] =
        "<!doctype html><html><head><meta charset=\"utf-8\">"
        "<title>ESP32-C5</title></head><body><pre id=\"output\">";
    static const char page_end[] =
        "</pre><script>"
        "const out=document.getElementById('output');"
        "let lines=out.textContent.startsWith('Esperando')?[]:[out.textContent];"
        "const ws=new WebSocket('ws://'+location.host+'/ws');"
        "ws.onmessage=e=>{lines.push(e.data);if(lines.length>20)lines.shift();out.textContent=lines.join('\\n');};"
        "ws.onclose=()=>{out.textContent+='\\n[WebSocket desconectado]';};"
        "</script></body></html>";
    char text_snapshot[sizeof(page_text)];
    char escaped_text[sizeof(page_text) * 6];

    portENTER_CRITICAL(&page_text_mux);
    memcpy(text_snapshot, page_text, sizeof(text_snapshot));
    portEXIT_CRITICAL(&page_text_mux);
    html_escape(escaped_text, sizeof(escaped_text), text_snapshot);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    if (httpd_resp_sendstr_chunk(req, page_start) != ESP_OK ||
        httpd_resp_sendstr_chunk(req, escaped_text) != ESP_OK ||
        httpd_resp_sendstr_chunk(req, page_end) != ESP_OK) {
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}


/** */
static esp_err_t websocket_origin_check(httpd_req_t *req)
{
    char origin[64];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
        strcmp(origin, "http://192.168.4.1") != 0) {
        ESP_LOGW(TAG, "Rejected WebSocket handshake from an unexpected Origin");
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t websocket_handler(httpd_req_t *req)
{
    // This project currently only streams UART data to the browser; incoming
    // application messages are consumed and ignored until commands are added.
    uint8_t payload[128];
    httpd_ws_frame_t frame = { .type = HTTPD_WS_TYPE_TEXT };
    esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.len > sizeof(payload)) {
        ESP_LOGW(TAG, "Rejected oversized WebSocket message (%u bytes)", (unsigned)frame.len);
        return ESP_FAIL;
    }
    frame.payload = payload;
    err = httpd_ws_recv_frame(req, &frame, sizeof(payload));
    if (err == ESP_OK && frame.len > 0) {
        ESP_LOGI(TAG, "Ignored %u-byte WebSocket client message", (unsigned)frame.len);
    }
    return err;
}

/**
 * @brief  Start the web server
 * @note  This function initializes and starts the HTTP server.
 */
static void start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = CONFIG_ESP_MAX_STA_CONN + 2;
    httpd_uri_t root = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_get_handler,
        .user_ctx = NULL,
    };
    httpd_uri_t websocket = {
        .uri = "/ws",
        .method = HTTP_GET,
        .handler = websocket_handler,
        .user_ctx = NULL,
        .is_websocket = true,
        .ws_pre_handshake_cb = websocket_origin_check,
    };

    ESP_ERROR_CHECK(httpd_start(&web_server, &config));
    ESP_ERROR_CHECK(httpd_register_uri_handler(web_server, &root));
    ESP_ERROR_CHECK(httpd_register_uri_handler(web_server, &websocket));
    ESP_LOGI(TAG, "Web page available at http://192.168.4.1/");
    ESP_LOGI(TAG, "WebSocket streaming endpoint: ws://192.168.4.1/ws");
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                                    int32_t event_id, void* event_data)
{
    if (event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t* event = (wifi_event_ap_staconnected_t*) event_data;
        ESP_LOGI(TAG, "station "MACSTR" join, AID=%d",
                 MAC2STR(event->mac), event->aid);
    } else if (event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t* event = (wifi_event_ap_stadisconnected_t*) event_data;
        ESP_LOGI(TAG, "station "MACSTR" leave, AID=%d, reason=%d",
                 MAC2STR(event->mac), event->aid, event->reason);
    }
}

void wifi_init_softap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = EXAMPLE_ESP_WIFI_SSID,
            .ssid_len = strlen(EXAMPLE_ESP_WIFI_SSID),
            .channel = EXAMPLE_ESP_WIFI_CHANNEL,
            .password = EXAMPLE_ESP_WIFI_PASS,
            .max_connection = EXAMPLE_MAX_STA_CONN,
#ifdef CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT
            .authmode = WIFI_AUTH_WPA3_PSK,
            .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
#else /* CONFIG_ESP_WIFI_SOFTAP_SAE_SUPPORT */
            .authmode = WIFI_AUTH_WPA2_PSK,
#endif
            .pmf_cfg = {
                    .required = true,
            },
#ifdef CONFIG_ESP_WIFI_BSS_MAX_IDLE_SUPPORT
            .bss_max_idle_cfg = {
                .period = WIFI_AP_DEFAULT_MAX_IDLE_PERIOD,
                .protected_keep_alive = 1,
            },
#endif
            .gtk_rekey_interval = EXAMPLE_GTK_REKEY_INTERVAL,
        },
    };
    if (strlen(EXAMPLE_ESP_WIFI_PASS) == 0 && wifi_config.ap.authmode != WIFI_AUTH_OWE) {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "wifi_init_softap finished. SSID:%s password:%s channel:%d",
             EXAMPLE_ESP_WIFI_SSID, EXAMPLE_ESP_WIFI_PASS, EXAMPLE_ESP_WIFI_CHANNEL);
}

void app_main(void)
{
    //Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
      ESP_ERROR_CHECK(nvs_flash_erase());
      ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "ESP_WIFI_MODE_AP");
    wifi_init_softap();
    start_web_server();
    ESP_ERROR_CHECK(uart_hal_start(uart_line_callback, NULL));
}
