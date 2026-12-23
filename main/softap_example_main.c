/**  WiFi softAP Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.

   @brief WiFi softAP Example with HTTP server and WebSocket support
   1. This example creates a WiFi softAP with the SSID and password configured via project configuration menu.
   2. It starts an HTTP server that serves a web page displaying the latest UART frame received.
   3. The web page includes a WebSocket connection to receive real-time updates of UART frames.
   4. The web page also includes a form to send messages via UART, which are forwarded to the ESP32-C5's UART interface.
   5. The web page includes HTML escaping to prevent XSS attacks when displaying UART frames on the web page.
   6. The web page includes buttons to set the WS2812 RGB LED, a brightness slider, and a R->G->B->R sweep option.
   Use http://192.168.4.1 to access the web page served by the ESP32-C5 softAP.

   @note This example requires the ESP32-C5 to be configured with the C23 language
   standard version.

*/
#include <string.h>
#include <stdbool.h>
#include <strings.h>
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
#include "rgb_led.h"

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
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        "<title>ESP32-C5</title><style>*{box-sizing:border-box}"
        "body{font-family:monospace;width:100%;max-width:60rem;margin:0 auto;padding:clamp(.5rem,3vw,1rem)}"
        "section{width:100%;min-width:0;border:1px solid #888;padding:clamp(.6rem,3vw,1rem);margin-bottom:1rem}"
        "form{display:flex;flex-wrap:wrap;gap:.5rem}input{flex:1 1 12rem;min-width:0;max-width:100%}"
        "button{flex:0 0 auto}#colors{display:flex;flex-wrap:wrap;gap:.5rem}pre{max-width:100%;white-space:pre-wrap;overflow-wrap:anywhere}"
        "@media(max-width:24rem){form{display:grid;grid-template-columns:minmax(0,1fr)}button{width:100%}}"
        "</style></head><body>"
        "<section><h2>Transmitir por UART</h2><form id=\"tx-form\">"
        "<input id=\"tx-input\" maxlength=\"127\" autocomplete=\"off\" placeholder=\"Escribe un mensaje\">"
        "<button id=\"tx-button\" type=\"submit\" disabled>Enviar</button></form>"
        "<p id=\"tx-status\">Conectando...</p></section>"
        "<section><h2>Color RGB WS2812</h2><div id=\"colors\"></div>"
        "<p><label>Brillo: <input id=\"tx-brightness\" type=\"range\" min=\"0\" max=\"255\" value=\"255\"> "
        "<span id=\"brightness-value\">255</span></label></p>"
        "<p><button id=\"sweep-button\" type=\"button\">Barrido R→G→B→R</button></p>"
        "<p id=\"led-status\">Listo.</p></section>"
        "<section><h2>Mensajes recibidos por UART</h2><pre id=\"output\">";
    static const char page_end[] =
        "</pre></section><script>"
        "const out=document.getElementById('output');"
        "const input=document.getElementById('tx-input'),button=document.getElementById('tx-button');"
        "const form=document.getElementById('tx-form'),status=document.getElementById('tx-status');"
        "let lines=out.textContent.startsWith('Esperando')?[]:[out.textContent];"
        "let pending=false,timer=null;"
        "const ws=new WebSocket('ws://'+location.host+'/ws');"
        "const colors=document.getElementById('colors'),ledStatus=document.getElementById('led-status');"
        "const brightnessInput=document.getElementById('tx-brightness'),brightnessValue=document.getElementById('brightness-value');"
        "const sweepButton=document.getElementById('sweep-button');"
        "let ledPending=false,lastColor=null,pendingSweep=false;"
        "const colorList=[['OFF','Apagado'],['RED','Rojo'],['GREEN','Verde'],['BLUE','Azul'],['YELLOW','Amarillo'],['CYAN','Cian'],['MAGENTA','Magenta'],['WHITE','Blanco']];"
        "function sendLed(color){if(ledPending||ws.readyState!==WebSocket.OPEN)return;ledPending=true;pendingSweep=false;ledStatus.textContent='Enviando...';ws.send('LED:'+color+':'+brightnessInput.value);}"
        "function sendSweep(){if(ledPending||ws.readyState!==WebSocket.OPEN)return;ledPending=true;pendingSweep=true;ledStatus.textContent='Enviando...';ws.send('LED:SWEEP:'+brightnessInput.value);}"
        "sweepButton.addEventListener('click',sendSweep);"
        "colorList.forEach(([name,label])=>{const b=document.createElement('button');b.type='button';b.textContent=label;b.addEventListener('click',()=>{lastColor=name;sendLed(name);});colors.appendChild(b);});"
        "brightnessInput.addEventListener('input',()=>{brightnessValue.textContent=brightnessInput.value;});"
        "brightnessInput.addEventListener('change',()=>{if(lastColor) sendLed(lastColor);});"
        "function updateButton(){button.disabled=pending||ws.readyState!==WebSocket.OPEN||!input.value.trim();}"
        "input.addEventListener('input',updateButton);"
        "ws.onopen=()=>{status.textContent='Conectado';updateButton();};"
        "ws.onmessage=e=>{if(e.data==='\\x1eSWEEP:OK'||e.data==='\\x1eSWEEP:ERR'){ledPending=false;pendingSweep=false;ledStatus.textContent=e.data.endsWith('OK')?'Barrido iniciado':'No se pudo iniciar el barrido';return;}if(e.data==='\\x1eLED:OK'||e.data==='\\x1eLED:ERR'){ledPending=false;pendingSweep=false;ledStatus.textContent=e.data.endsWith('OK')?'Color enviado':'No se pudo cambiar el color';return;}if(e.data==='\\x1eTX:OK'||e.data==='\\x1eTX:ERR'){"
        "pending=false;clearTimeout(timer);status.textContent=e.data.endsWith('OK')?'Enviado por UART':'No se pudo transmitir';"
        "if(e.data.endsWith('OK'))input.value='';updateButton();return;}"
        "lines.push(e.data);if(lines.length>20)lines.shift();out.textContent=lines.join('\\n');};"
        "form.addEventListener('submit',e=>{e.preventDefault();if(button.disabled)return;"
        "pending=true;status.textContent='Transmitiendo...';ws.send(input.value);updateButton();"
        "timer=setTimeout(()=>{pending=false;status.textContent='Sin confirmación del ESP';updateButton();},5000);});"
        "ws.onclose=()=>{pending=false;clearTimeout(timer);status.textContent='WebSocket desconectado';updateButton();};"
        "ws.onerror=()=>{status.textContent='Error en WebSocket';};"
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


/**
 * @brief  Check the Origin header for WebSocket handshake requests
 * @param  req Pointer to the HTTP request
 * @return ESP_OK if the Origin is allowed, ESP_FAIL otherwise
 */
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

/**
 * @brief  Parse a WebSocket command for the RGB LED (PWM)
 * @param  payload Message payload
 * @param  length  Payload length
 * @param  color   Output color when the message is an LED command
 * @return true if the message is an LED command, false otherwise
 */
static bool color_token_equals(const char *token, size_t length, const char *name)
{
    const size_t name_length = strlen(name);
    return length == name_length && strncasecmp(token, name, length) == 0;
}

static bool parse_led_command(const char *payload, size_t length, rgb_led_color_t *color, uint8_t *brightness)
{
    static const char prefix[] = "LED:";
    const size_t prefix_length = sizeof(prefix) - 1;
    if (length <= prefix_length || strncasecmp(payload, prefix, prefix_length) != 0) {
        return false;
    }

    static const struct {
        rgb_led_color_t value;
        const char *name;
    } colors[] = {
        { RGB_LED_RED, "RED" },
        { RGB_LED_GREEN, "GREEN" },
        { RGB_LED_BLUE, "BLUE" },
        { RGB_LED_YELLOW, "YELLOW" },
        { RGB_LED_CYAN, "CYAN" },
        { RGB_LED_MAGENTA, "MAGENTA" },
        { RGB_LED_WHITE, "WHITE" },
        { RGB_LED_OFF, "OFF" },
    };

    const char *value = payload + prefix_length;
    const char *separator = memchr(value, ':', length - prefix_length);
    const size_t value_length = separator ? (size_t)(separator - value) : (length - prefix_length);

    bool matched = false;
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        if (color_token_equals(value, value_length, colors[i].name)) {
            *color = colors[i].value;
            matched = true;
            break;
        }
    }
    if (!matched) {
        return false;
    }

    if (separator == NULL) {
        *brightness = 255;
        return true;
    }

    const char *brightness_text = separator + 1;
    const size_t brightness_length = length - (brightness_text - payload);
    if (brightness_length == 0) {
        *brightness = 255;
        return true;
    }

    uint32_t brightness_value = 0;
    for (size_t i = 0; i < brightness_length; ++i) {
        if (brightness_text[i] < '0' || brightness_text[i] > '9') {
            return false;
        }
        brightness_value = brightness_value * 10u + (uint32_t)(brightness_text[i] - '0');
        if (brightness_value > 255u) {
            return false;
        }
    }
    *brightness = (uint8_t)brightness_value;
    return true;
}

static bool parse_sweep_command(const char *payload, size_t length, uint8_t *brightness)
{
    static const char prefix[] = "LED:SWEEP";
    const size_t prefix_length = sizeof(prefix) - 1;
    if (length < prefix_length || strncasecmp(payload, prefix, prefix_length) != 0) {
        return false;
    }

    const char *cursor = payload + prefix_length;
    size_t remaining = length - prefix_length;
    if (remaining == 0) {
        *brightness = 255;
        return true;
    }
    if (cursor[0] != ':') {
        return false;
    }
    cursor++;
    remaining--;
    if (remaining == 0) {
        *brightness = 255;
        return true;
    }

    uint32_t value = 0;
    for (size_t i = 0; i < remaining; ++i) {
        if (cursor[i] < '0' || cursor[i] > '9') {
            return false;
        }
        value = value * 10u + (uint32_t)(cursor[i] - '0');
        if (value > 255u) {
            return false;
        }
    }
    *brightness = (uint8_t)value;
    return true;
}

/**
 * @brief  Handle WebSocket messages
 * @param  req Pointer to the HTTP request
 * @return ESP_OK if the message is handled successfully, ESP_FAIL otherwise
 */
static esp_err_t websocket_handler(httpd_req_t *req)
{
    // Browser messages are either LED commands or newline-terminated UART1 lines.
    uint8_t payload[128];
    httpd_ws_frame_t frame = { .type = HTTPD_WS_TYPE_TEXT };
    esp_err_t err = httpd_ws_recv_frame(req, &frame, 0);
    if (err != ESP_OK) {
        return err;
    }
    if (frame.len > 127) {
        ESP_LOGW(TAG, "Rejected oversized WebSocket message (%u bytes)", (unsigned)frame.len);
        return ESP_FAIL;
    }
    frame.payload = payload;
    err = httpd_ws_recv_frame(req, &frame, sizeof(payload));
    if (err != ESP_OK) {
        return err;
    }

    uint8_t sweep_brightness = 255;
    if (frame.type == HTTPD_WS_TYPE_TEXT && frame.len > 0 &&
        parse_sweep_command((const char *)payload, frame.len, &sweep_brightness)) {
        esp_err_t sweep_err = rgb_led_start_sweep(sweep_brightness);
        static const char sweep_ok[] = "\x1eSWEEP:OK";
        static const char sweep_nack[] = "\x1eSWEEP:ERR";
        const char *ack = sweep_err == ESP_OK ? sweep_ok : sweep_nack;
        size_t ack_len = sweep_err == ESP_OK ? sizeof(sweep_ok) - 1 : sizeof(sweep_nack) - 1;
        ESP_LOGI(TAG, "WS2812 sweep start brightness %u (%s)", (unsigned)sweep_brightness,
                 esp_err_to_name(sweep_err));
        httpd_ws_frame_t reply = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)ack,
            .len = ack_len,
        };
        return httpd_ws_send_frame(req, &reply);
    }

    rgb_led_color_t color;
    uint8_t brightness = 255;
    if (frame.type == HTTPD_WS_TYPE_TEXT && frame.len > 0 &&
        parse_led_command((const char *)payload, frame.len, &color, &brightness)) {
        esp_err_t stop_err = rgb_led_stop_sweep();
        if (stop_err != ESP_OK) {
            static const char stop_nack[] = "\x1eLED:ERR";
            static const char *nack = stop_nack;
            size_t nack_len = sizeof(stop_nack) - 1;
            ESP_LOGW(TAG, "Cannot stop WS2812 sweep: %s", esp_err_to_name(stop_err));
            httpd_ws_frame_t reply = {
                .type = HTTPD_WS_TYPE_TEXT,
                .payload = (uint8_t *)nack,
                .len = nack_len,
            };
            return httpd_ws_send_frame(req, &reply);
        }

        esp_err_t led_err = rgb_led_set_brightness(color, brightness);
        static const char led_ack[] = "\x1eLED:OK";
        static const char led_nack[] = "\x1eLED:ERR";
        const char *ack = led_err == ESP_OK ? led_ack : led_nack;
        size_t ack_len = led_err == ESP_OK ? sizeof(led_ack) - 1 : sizeof(led_nack) - 1;
        ESP_LOGI(TAG, "WS2812 set to %s at brightness %u (%s)", rgb_led_color_name(color),
                 (unsigned)brightness, esp_err_to_name(led_err));
        httpd_ws_frame_t reply = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)ack,
            .len = ack_len,
        };
        return httpd_ws_send_frame(req, &reply);
    }

    static const char ack[] = "\x1eTX:OK";
    static const char nack[] = "\x1eTX:ERR";
    esp_err_t tx_err = frame.type == HTTPD_WS_TYPE_TEXT && frame.len > 0
        ? uart_hal_write_line((const char *)payload, frame.len)
        : ESP_ERR_INVALID_ARG;
    httpd_ws_frame_t reply = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)(tx_err == ESP_OK ? ack : nack),
        .len = tx_err == ESP_OK ? sizeof(ack) - 1 : sizeof(nack) - 1,
    };
    if (tx_err == ESP_OK) {
        ESP_LOGI(TAG, "Forwarded %u-byte WebSocket message to UART1", (unsigned)frame.len);
    }
    return httpd_ws_send_frame(req, &reply);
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

/**
 * @brief  Handle WiFi events
 * @param  arg Pointer to the argument
 * @param  event_base Base of the event
 * @param  event_id ID of the event
 * @param  event_data Pointer to the event data
 */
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

/**
 * @brief  Initialize WiFi in softAP mode
 * @note  This function initializes the WiFi driver, sets up the softAP configuration,
 *        and starts the WiFi in softAP mode.
 */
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

/**
 * @brief  Main application function
 * @note  This function is the entry point of the application and initializes the necessary components.
 */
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

    esp_err_t led_err = rgb_led_init();
    if (led_err != ESP_OK) {
        ESP_LOGE(TAG, "RGB LED init failed: %s", esp_err_to_name(led_err));
    }

#if CONFIG_ESP_RGB_LED_BOOT_TEST
    if (led_err == ESP_OK) {
        ESP_LOGI(TAG, "WS2812 boot test starting");
        rgb_led_set(RGB_LED_RED);
        vTaskDelay(pdMS_TO_TICKS(1000));
        rgb_led_set(RGB_LED_GREEN);
        vTaskDelay(pdMS_TO_TICKS(1000));
        rgb_led_set(RGB_LED_BLUE);
        vTaskDelay(pdMS_TO_TICKS(1000));
        rgb_led_set(RGB_LED_WHITE);
        vTaskDelay(pdMS_TO_TICKS(1000));
        rgb_led_off();
        ESP_LOGI(TAG, "WS2812 boot test finished");
    }
#endif

    start_web_server();
    ESP_ERROR_CHECK(uart_hal_start(uart_line_callback, NULL));
}
