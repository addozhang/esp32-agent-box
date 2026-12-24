#include "net/usb_transport.h"
#include "app_config.h"
#include "audio/chime_player.h"
#include "core/buddy_state.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "usb_tr";

#define USB_FRAME_PREFIX      "@@AGB "
#define USB_HELLO_INTERVAL_MS 1500LL
#define USB_LINK_TIMEOUT_MS   25000LL

static volatile bool s_usb_ok     = false;
static volatile bool s_started    = false;
static char          s_rx_line[4096];
static size_t        s_rx_len     = 0;

static bool usb_write_frame(const char *json_payload)
{
    if (!json_payload) return false;
    char buf[256];
    int len = snprintf(buf, sizeof(buf), "\n" USB_FRAME_PREFIX "%s\n", json_payload);
    if (len <= 0 || len >= (int)sizeof(buf)) return false;

    int written = usb_serial_jtag_write_bytes(buf, (size_t)len, pdMS_TO_TICKS(30));
    return written == len;
}

static void handle_complete_line(const char *line, int64_t now_ms, int64_t *last_rx_ms, int64_t *suppress_hello_until_ms)
{
    const char *tag = strstr(line, USB_FRAME_PREFIX);
    if (!tag) return;

    const char *json = tag + strlen(USB_FRAME_PREFIX);
    while (*json == ' ' || *json == '\t') json++;
    size_t json_len = strlen(json);
    if (json_len == 0) return;

    /* Clean host pause/shutdown notification: immediately yield back to Wi-Fi WS */
    if (strstr(json, "\"usb_bye\"") != NULL) {
        if (s_usb_ok) {
            s_usb_ok = false;
            buddy_state_set_transport(false);
            buddy_state_set_bridge(false, "");
            ESP_LOGI(TAG, "USB bridge paused by host (usb_bye), switching to Wi-Fi");
        }
        *suppress_hello_until_ms = now_ms + 2500LL;
        return;
    }

    chime_type_t chime = CHIME_DONE;
    bool has_chime = false;
    if (!buddy_apply_json(json, json_len, &chime, &has_chime)) {
        return;
    }

    *last_rx_ms = now_ms;
    *suppress_hello_until_ms = 0;
    if (!s_usb_ok) {
        s_usb_ok = true;
        buddy_state_set_transport(true);
        buddy_state_set_bridge(true, "USB");
        buddy_state_show_toast("USB CONNECTED", 1400);
        ESP_LOGI(TAG, "USB bridge link established");
    }
    if (has_chime) {
        chime_player_play(chime, false);
    }
}

static void usb_rx_task(void *arg)
{
    (void)arg;
    uint8_t chunk[256];
    int64_t last_rx_ms = 0;
    int64_t last_hello_ms = 0;
    int64_t suppress_hello_until_ms = 0;

    while (1) {
        int n = usb_serial_jtag_read_bytes(chunk, sizeof(chunk), pdMS_TO_TICKS(100));
        int64_t now_ms = esp_timer_get_time() / 1000LL;

        if (n > 0) {
            for (int i = 0; i < n; i++) {
                char c = (char)chunk[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    if (s_rx_len > 0) {
                        s_rx_line[s_rx_len] = '\0';
                        handle_complete_line(s_rx_line, now_ms, &last_rx_ms, &suppress_hello_until_ms);
                        s_rx_len = 0;
                    }
                } else if (s_rx_len + 1 < sizeof(s_rx_line)) {
                    s_rx_line[s_rx_len++] = c;
                } else {
                    /* Overflow guard: drop corrupted/oversized line */
                    s_rx_len = 0;
                }
            }
        }

        bool hw_conn = usb_serial_jtag_is_connected();

        if (s_usb_ok && (!hw_conn || (now_ms - last_rx_ms > USB_LINK_TIMEOUT_MS))) {
            s_usb_ok = false;
            s_rx_len = 0;
            buddy_state_set_transport(false);
            buddy_state_set_bridge(false, "");
            buddy_state_show_toast("USB DISCONNECTED", 1400);
            ESP_LOGI(TAG, "USB bridge link lost (hw=%d)", hw_conn ? 1 : 0);
        }

        if (!s_usb_ok && hw_conn &&
            now_ms >= suppress_hello_until_ms &&
            (now_ms - last_hello_ms >= USB_HELLO_INTERVAL_MS)) {
            last_hello_ms = now_ms;
            char hello[128];
            snprintf(hello, sizeof(hello),
                     "{\"type\":\"usb_hello\",\"app\":\"%s\",\"version\":\"%s\"}",
                     APP_NAME, APP_VERSION);
            usb_write_frame(hello);
        }
    }
}

esp_err_t usb_transport_start(void)
{
    if (s_started) return ESP_OK;

    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = 2048,
        .rx_buffer_size = 4096,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "usb_serial_jtag_driver_install failed: %s", esp_err_to_name(err));
        return err;
    }

    /* Share the interrupt-driven ringbuffer with ESP_LOG (50ms fail-fast when no host listens) */
    usb_serial_jtag_vfs_use_driver();
    s_started = true;

    xTaskCreate(usb_rx_task, "usb_rx", 6144, NULL, 5, NULL);
    ESP_LOGI(TAG, "USB serial transport started (@@AGB framing)");
    return ESP_OK;
}

bool usb_transport_is_connected(void)
{
    return s_usb_ok;
}

bool usb_transport_send_action(const char *action)
{
    if (!s_usb_ok || !action) return false;
    char json[128];
    int len = snprintf(json, sizeof(json),
                       "{\"type\":\"device_action\",\"action\":\"%s\"}", action);
    if (len <= 0 || len >= (int)sizeof(json)) return false;
    return usb_write_frame(json);
}
