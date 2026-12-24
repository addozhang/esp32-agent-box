#include "net/net_manager.h"
#include "net/usb_transport.h"
#include "app_config.h"
#include "audio/chime_player.h"
#include "core/buddy_state.h"
#include "core/config_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "cJSON.h"

static const char *TAG = "net_mgr";

#define STA_FALLBACK_AP_TIMEOUT_MS 20000LL

static esp_netif_t                  *s_sta_netif = NULL;
static esp_netif_t                  *s_ap_netif  = NULL;
static esp_websocket_client_handle_t s_ws        = NULL;
static httpd_handle_t                s_httpd     = NULL;
static TaskHandle_t                  s_dns_task  = NULL;
static volatile bool                 s_wifi_ok   = false;
static volatile bool                 s_ws_ok     = false;
static volatile bool                 s_ap_mode   = false;
static volatile bool                 s_ap_request = false;
static volatile bool                 s_ever_connected = false;
static volatile bool                 s_sta_need_reconnect = false;
static volatile int64_t              s_next_reconnect_ms = 0;
static volatile int64_t              s_sta_start_ms = 0;
static uint32_t                      s_subnet_bcast = 0;
static bool                          s_sntp_done = false;
static char                          s_bridge_ip[20] = {0};
static int                           s_bridge_port   = BRIDGE_DEFAULT_PORT;
static int                           s_retry_cnt     = 0;

/* Reassemble fragmented WebSocket text frames safely */
static char   s_ws_rx_buf[4096];
static size_t s_ws_rx_len = 0;

static void start_sntp(void)
{
    if (s_sntp_done) return;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    if (esp_netif_sntp_init(&cfg) == ESP_OK) {
        s_sntp_done = true;
        ESP_LOGI(TAG, "SNTP started (ntp.aliyun.com)");
    }
}

/* ==================== Minimal SoftAP Setup Portal ==================== */
static const char SETUP_HTML[] =
    "<!doctype html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>AgentBox Setup</title>"
    "<style>body{background:#0b0907;color:#fde68a;font-family:monospace;padding:24px;}"
    "form{max-width:340px;margin:auto;background:#17120c;padding:20px;border:1px solid #f59e0b;border-radius:12px;}"
    "input{width:100%;box-sizing:border-box;padding:10px;margin:6px 0 14px;background:#0b0907;color:#fff;border:1px solid #78350f;border-radius:6px;}"
    "button{width:100%;padding:12px;background:#f59e0b;color:#0b0907;font-weight:bold;border:0;border-radius:6px;cursor:pointer;}</style>"
    "</head><body><form method='POST' action='/save'>"
    "<h2>AGENTBOX WIFI SETUP</h2>"
    "<label>Wi-Fi SSID</label><input name='ssid' required>"
    "<label>Wi-Fi Password</label><input name='pass' type='password'>"
    "<label>Bridge WS URL (optional)</label><input name='bridge' placeholder='auto-discover'>"
    "<button type='submit'>SAVE &amp; REBOOT</button></form>"
    "<form method='POST' action='/reboot' style='margin-top:12px'>"
    "<button type='submit' style='background:#334155;color:#fde68a'>CANCEL &amp; REBOOT</button>"
    "</form></body></html>";

static void url_decode(char *dst, const char *src, size_t max_len)
{
    size_t i = 0;
    while (*src && i + 1 < max_len) {
        if (*src == '+') {
            dst[i++] = ' ';
            src++;
        } else if (*src == '%' && src[1] && src[2]) {
            char hex[3] = { src[1], src[2], '\0' };
            dst[i++] = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            dst[i++] = *src++;
        }
    }
    dst[i] = '\0';
}

static void get_form_field(const char *body, const char *key, char *out, size_t max_len)
{
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *val = p + klen + 1;
            const char *amp = strchr(val, '&');
            size_t len = amp ? (size_t)(amp - val) : strlen(val);
            char enc[256];
            if (len >= sizeof(enc)) len = sizeof(enc) - 1;
            memcpy(enc, val, len);
            enc[len] = '\0';
            url_decode(out, enc, max_len);
            return;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
}

static esp_err_t setup_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, SETUP_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t setup_save_handler(httpd_req_t *req)
{
    char body[512];
    int received = httpd_req_recv(req, body, sizeof(body) - 1);
    if (received <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
        return ESP_FAIL;
    }
    body[received] = '\0';

    char ssid[33], pass[65], bridge[128];
    get_form_field(body, "ssid", ssid, sizeof(ssid));
    get_form_field(body, "pass", pass, sizeof(pass));
    get_form_field(body, "bridge", bridge, sizeof(bridge));

    config_store_save_wifi(ssid, pass, bridge);
    httpd_resp_sendstr(req, "Saved! Rebooting AgentBox...");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

static esp_err_t setup_reboot_handler(httpd_req_t *req)
{
    httpd_resp_sendstr(req, "Rebooting AgentBox...");
    vTaskDelay(pdMS_TO_TICKS(600));
    esp_restart();
    return ESP_OK;
}

static esp_err_t captive_redirect_handler(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_sendstr(req, "Redirecting to http://192.168.4.1/");
}

/* Minimal Captive Portal DNS server (answers all A queries with 192.168.4.1) */
static void captive_dns_task(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    uint8_t req[256];
    uint8_t resp[280];

    while (s_ap_mode) {
        struct sockaddr_in client;
        socklen_t clen = sizeof(client);
        int len = recvfrom(sock, req, sizeof(req), 0, (struct sockaddr *)&client, &clen);
        if (len < 12 || len > 220) continue;

        memcpy(resp, req, (size_t)len);
        resp[2] = 0x81; /* Standard response, recursion available */
        resp[3] = 0x80;
        resp[6] = 0x00;
        resp[7] = 0x01; /* 1 answer */
        resp[8] = 0x00;
        resp[9] = 0x00;
        resp[10] = 0x00;
        resp[11] = 0x00;

        /* Append pointer to QNAME (0xC00C), Type A, Class IN, TTL 60, RDLEN 4, 192.168.4.1 */
        const uint8_t answer[16] = {
            0xC0, 0x0C,
            0x00, 0x01,
            0x00, 0x01,
            0x00, 0x00, 0x00, 0x3C,
            0x00, 0x04,
            192, 168, 4, 1
        };
        memcpy(resp + len, answer, sizeof(answer));
        sendto(sock, resp, (size_t)len + sizeof(answer), 0,
               (struct sockaddr *)&client, clen);
    }

    close(sock);
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

static void stop_ws_client(void);

static void enter_ap_setup_internal(void)
{
    if (s_ap_mode) return;

    s_ap_mode = true;
    s_ap_request = false;
    s_sta_need_reconnect = false;
    s_wifi_ok = false;

    stop_ws_client();
    (void)esp_wifi_stop();

    if (!s_ap_netif) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }

    wifi_config_t ap_cfg;
    memset(&ap_cfg, 0, sizeof(ap_cfg));
    strlcpy((char *)ap_cfg.ap.ssid, APP_AP_SSID, sizeof(ap_cfg.ap.ssid));
    strlcpy((char *)ap_cfg.ap.password, APP_AP_PASS, sizeof(ap_cfg.ap.password));
    ap_cfg.ap.ssid_len = (uint8_t)strlen(APP_AP_SSID);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    buddy_state_set_wifi(false, true, "192.168.4.1");
    if (!usb_transport_is_connected()) {
        buddy_state_set_bridge(false, "");
    }

    if (!s_httpd) {
        httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
        if (httpd_start(&s_httpd, &hcfg) == ESP_OK) {
            httpd_uri_t u_root   = { .uri = "/",       .method = HTTP_GET,  .handler = setup_get_handler };
            httpd_uri_t u_save   = { .uri = "/save",   .method = HTTP_POST, .handler = setup_save_handler };
            httpd_uri_t u_reboot = { .uri = "/reboot", .method = HTTP_POST, .handler = setup_reboot_handler };
            httpd_register_uri_handler(s_httpd, &u_root);
            httpd_register_uri_handler(s_httpd, &u_save);
            httpd_register_uri_handler(s_httpd, &u_reboot);
            httpd_register_err_handler(s_httpd, HTTPD_404_NOT_FOUND, captive_redirect_handler);
        }
    }

    if (!s_dns_task) {
        xTaskCreate(captive_dns_task, "captive_dns", 3072, NULL, 3, &s_dns_task);
    }

    ESP_LOGW(TAG, "Started SoftAP '%s' (pass=%s) at http://192.168.4.1",
             APP_AP_SSID, APP_AP_PASS);
}

void net_manager_enter_ap_setup(void)
{
    if (!s_ap_mode) {
        s_ap_request = true;
    }
}

bool net_manager_is_ap_mode(void)
{
    return s_ap_mode;
}

/* ==================== Wi-Fi Event Handler ==================== */
static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (!s_ap_mode) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_ok = false;
        s_ws_ok   = false;
        if (s_ap_mode) return;
        buddy_state_set_wifi(false, false, "0.0.0.0");
        if (!usb_transport_is_connected()) {
            buddy_state_set_bridge(false, "");
        }
        s_retry_cnt++;
        int delay_ms = (s_retry_cnt < 5) ? 1000 : 2500;
        s_next_reconnect_ms = (esp_timer_get_time() / 1000LL) + delay_ms;
        s_sta_need_reconnect = true;
        ESP_LOGW(TAG, "Wi-Fi disconnected (retry #%d), reconnecting in %dms...", s_retry_cnt, delay_ms);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        char ip[20];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_subnet_bcast = ev->ip_info.ip.addr | (~ev->ip_info.netmask.addr);
        s_wifi_ok = true;
        s_ever_connected = true;
        s_sta_need_reconnect = false;
        s_retry_cnt = 0;
        buddy_state_set_wifi(true, false, ip);
        ESP_LOGI(TAG, "Wi-Fi connected, IP=%s", ip);
        start_sntp();
    }
}

/* ==================== WebSocket Event Handler ==================== */
static void process_ndjson_chunk(const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\n') {
            if (s_ws_rx_len > 0) {
                s_ws_rx_buf[s_ws_rx_len] = '\0';
                chime_type_t chime = CHIME_DONE;
                bool has_chime = false;
                buddy_apply_json(s_ws_rx_buf, s_ws_rx_len, &chime, &has_chime);
                if (has_chime) {
                    chime_player_play(chime, false);
                }
                s_ws_rx_len = 0;
            }
        } else if (s_ws_rx_len + 1 < sizeof(s_ws_rx_buf)) {
            s_ws_rx_buf[s_ws_rx_len++] = c;
        }
    }
}

static void ws_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg; (void)base;
    esp_websocket_event_data_t *data = (esp_websocket_event_data_t *)event_data;
    switch (event_id) {
    case WEBSOCKET_EVENT_CONNECTED:
        s_ws_ok = true;
        s_ws_rx_len = 0;
        if (!usb_transport_is_connected()) {
            buddy_state_set_transport(false);
            buddy_state_set_bridge(true, s_bridge_ip);
        }
        ESP_LOGI(TAG, "Connected to bridge ws://%s:%d/ws", s_bridge_ip, s_bridge_port);
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR:
        s_ws_ok = false;
        s_ws_rx_len = 0;
        if (!usb_transport_is_connected()) {
            buddy_state_set_bridge(false, s_bridge_ip);
        }
        break;
    case WEBSOCKET_EVENT_DATA:
        if (usb_transport_is_connected()) {
            break; /* USB takes priority; prevent duplicate alerts */
        }
        if (data->op_code == 0x01 && data->data_ptr && data->data_len > 0) {
            process_ndjson_chunk(data->data_ptr, (size_t)data->data_len);
            if (data->payload_offset + data->data_len >= data->payload_len && s_ws_rx_len > 0) {
                /* Flush frame if server didn't append trailing newline */
                process_ndjson_chunk("\n", 1);
            }
        }
        break;
    default:
        break;
    }
}

static bool discover_bridge_udp(char *out_ip, size_t ip_len, int *out_port)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) return false;

    int bcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
    struct timeval tv = { .tv_sec = 1, .tv_usec = 200000 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in dst = {
        .sin_family = AF_INET,
        .sin_port = htons(BRIDGE_DISCOVER_PORT),
        .sin_addr.s_addr = htonl(INADDR_BROADCAST),
    };
    const char *probe = "AGENTBOX_DISCOVER";
    sendto(sock, probe, strlen(probe), 0, (struct sockaddr *)&dst, sizeof(dst));
    if (s_subnet_bcast != 0 && s_subnet_bcast != htonl(INADDR_BROADCAST)) {
        struct sockaddr_in sdst = dst;
        sdst.sin_addr.s_addr = s_subnet_bcast;
        sendto(sock, probe, strlen(probe), 0, (struct sockaddr *)&sdst, sizeof(sdst));
    }

    char buf[128];
    struct sockaddr_in src;
    socklen_t slen = sizeof(src);
    int n = recvfrom(sock, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&src, &slen);
    close(sock);

    if (n <= 0) return false;
    buf[n] = '\0';

    int port = BRIDGE_DEFAULT_PORT;
    cJSON *root = cJSON_Parse(buf);
    if (root) {
        cJSON *p = cJSON_GetObjectItemCaseSensitive(root, "ws_port");
        if (cJSON_IsNumber(p)) port = (int)p->valuedouble;
        cJSON_Delete(root);
    }

    char ip_tmp[20];
    inet_ntoa_r(src.sin_addr, ip_tmp, sizeof(ip_tmp));
    strlcpy(out_ip, ip_tmp, ip_len);
    *out_port = port;
    ESP_LOGI(TAG, "Discovered bridge at %s:%d", out_ip, *out_port);
    return true;
}

static void stop_ws_client(void)
{
    if (s_ws) {
        esp_websocket_client_stop(s_ws);
        esp_websocket_client_destroy(s_ws);
        s_ws = NULL;
    }
    s_ws_ok = false;
}

static void bridge_client_task(void *arg)
{
    (void)arg;
    int64_t last_connected_ms = 0;
    bool prev_usb_active = false;

    while (1) {
        if (s_ap_request && !s_ap_mode) {
            enter_ap_setup_internal();
        }

        if (usb_transport_is_connected()) {
            if (s_ws) {
                stop_ws_client();
                ESP_LOGI(TAG, "Paused Wi-Fi WebSocket (USB link active)");
            }
            prev_usb_active = true;
            s_sta_start_ms = esp_timer_get_time() / 1000LL; /* Defer Wi-Fi AP fallback while USB works */
            buddy_state_set_transport(true);
            buddy_state_set_bridge(true, "USB");
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        } else if (prev_usb_active) {
            prev_usb_active = false;
            last_connected_ms = 0;
            if (s_wifi_ok && !s_ap_mode) {
                buddy_state_show_toast("USB -> WIFI", 1400);
            }
        }

        if (s_ap_mode) {
            if (s_ws) stop_ws_client();
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        if (!s_wifi_ok) {
            if (s_ws) stop_ws_client();
            int64_t now_ms = esp_timer_get_time() / 1000LL;
            if (!s_ever_connected && s_sta_start_ms > 0 &&
                (now_ms - s_sta_start_ms >= STA_FALLBACK_AP_TIMEOUT_MS)) {
                ESP_LOGW(TAG, "Wi-Fi STA connect timed out after 20s, entering SoftAP setup");
                buddy_state_show_toast("WIFI TIMEOUT -> AP", 2500);
                chime_player_play(CHIME_TICK, false);
                enter_ap_setup_internal();
                continue;
            }
            if (s_sta_need_reconnect && now_ms >= s_next_reconnect_ms) {
                s_sta_need_reconnect = false;
                esp_wifi_connect();
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        if (s_ws_ok) {
            last_connected_ms = esp_timer_get_time() / 1000LL;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        int64_t now_ms = esp_timer_get_time() / 1000LL;
        if (s_ws && (now_ms - last_connected_ms < 6000)) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        /* Need fresh connection or re-discovery */
        if (s_ws) stop_ws_client();

        agent_box_config_t cfg;
        config_store_get(&cfg);
        char url[160];

        if (cfg.bridge_url[0] != '\0') {
            strlcpy(url, cfg.bridge_url, sizeof(url));
            strlcpy(s_bridge_ip, "custom", sizeof(s_bridge_ip));
        } else {
            if (!discover_bridge_udp(s_bridge_ip, sizeof(s_bridge_ip), &s_bridge_port)) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            snprintf(url, sizeof(url), "ws://%s:%d/ws", s_bridge_ip, s_bridge_port);
        }

        esp_websocket_client_config_t ws_cfg = {
            .uri = url,
            .buffer_size = 4096,
            .reconnect_timeout_ms = 2500,
            .network_timeout_ms = 5000,
            .disable_auto_reconnect = false,
        };
        s_ws = esp_websocket_client_init(&ws_cfg);
        if (s_ws) {
            esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event_handler, NULL);
            last_connected_ms = esp_timer_get_time() / 1000LL;
            esp_websocket_client_start(s_ws);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

esp_err_t net_manager_start(void)
{
    /* Start USB Serial transport immediately so unconfigured boards are plug-and-play over USB */
    (void)usb_transport_start();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    if (!config_store_has_wifi()) {
        enter_ap_setup_internal();
        xTaskCreate(bridge_client_task, "bridge_ws", 6144, NULL, 5, NULL);
        return ESP_OK;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    agent_box_config_t cfg;
    config_store_get(&cfg);
    wifi_config_t sta_cfg = {0};
    strlcpy((char *)sta_cfg.sta.ssid, cfg.wifi_ssid, sizeof(sta_cfg.sta.ssid));
    strlcpy((char *)sta_cfg.sta.password, cfg.wifi_pass, sizeof(sta_cfg.sta.password));
    sta_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE)); /* Keep UDP discovery & WS snappy */
    s_ever_connected = false;
    s_sta_start_ms = esp_timer_get_time() / 1000LL;
    ESP_ERROR_CHECK(esp_wifi_start());

    xTaskCreate(bridge_client_task, "bridge_ws", 6144, NULL, 5, NULL);
    ESP_LOGI(TAG, "STA connecting to SSID='%s'...", cfg.wifi_ssid);
    return ESP_OK;
}

bool net_send_device_action(const char *action)
{
    if (!action) return false;
    if (usb_transport_is_connected()) {
        return usb_transport_send_action(action);
    }
    if (!s_ws || !s_ws_ok || !esp_websocket_client_is_connected(s_ws)) {
        return false;
    }
    char msg[96];
    int len = snprintf(msg, sizeof(msg), "{\"type\":\"device_action\",\"action\":\"%s\"}\n", action);
    if (len <= 0) return false;
    int sent = esp_websocket_client_send_text(s_ws, msg, len, pdMS_TO_TICKS(150));
    return sent == len;
}
