#include "core/config_store.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"

static const char *TAG        = "config_store";
static const char *NVS_NS     = "agent_box";
static const char *PREV_NS    = "agy_box";
static const char *LEGACY_NS  = "desk_ai";

static agent_box_config_t s_cfg;
static SemaphoreHandle_t s_lock = NULL;

static void read_str_safe(nvs_handle_t h, const char *key, char *dst, size_t max_len)
{
    size_t len = max_len;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK) {
        /* leave unchanged */
    }
}

esp_err_t config_store_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.volume     = 80;
    s_cfg.muted      = false;
    s_cfg.rot_invert = false;
    s_cfg.ui_theme   = 0; /* Default to Style D (Retro Dot-Matrix) */

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    bool loaded_current = false;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        loaded_current = true;
        read_str_safe(h, "wifi_ssid",  s_cfg.wifi_ssid,  sizeof(s_cfg.wifi_ssid));
        read_str_safe(h, "wifi_pass",  s_cfg.wifi_pass,  sizeof(s_cfg.wifi_pass));
        read_str_safe(h, "bridge_url", s_cfg.bridge_url, sizeof(s_cfg.bridge_url));
        uint8_t u8 = 0;
        if (nvs_get_u8(h, "volume",  &u8) == ESP_OK && u8 <= 100) s_cfg.volume = u8;
        if (nvs_get_u8(h, "muted",   &u8) == ESP_OK) s_cfg.muted = (u8 != 0);
        if (nvs_get_u8(h, "rot_inv", &u8) == ESP_OK) s_cfg.rot_invert = (u8 != 0);
        if (nvs_get_u8(h, "ui_thm",  &u8) == ESP_OK && u8 <= 1) s_cfg.ui_theme = u8;
        nvs_close(h);
    }

    /* Zero-touch migration from previous 'agy_box' namespace (all keys) */
    if (!loaded_current || s_cfg.wifi_ssid[0] == '\0') {
        nvs_handle_t ph;
        if (nvs_open(PREV_NS, NVS_READONLY, &ph) == ESP_OK) {
            if (s_cfg.wifi_ssid[0] == '\0') {
                read_str_safe(ph, "wifi_ssid",  s_cfg.wifi_ssid,  sizeof(s_cfg.wifi_ssid));
                read_str_safe(ph, "wifi_pass",  s_cfg.wifi_pass,  sizeof(s_cfg.wifi_pass));
                read_str_safe(ph, "bridge_url", s_cfg.bridge_url, sizeof(s_cfg.bridge_url));
            }
            if (!loaded_current) {
                uint8_t u8 = 0;
                if (nvs_get_u8(ph, "volume",  &u8) == ESP_OK && u8 <= 100) s_cfg.volume = u8;
                if (nvs_get_u8(ph, "muted",   &u8) == ESP_OK) s_cfg.muted = (u8 != 0);
                if (nvs_get_u8(ph, "rot_inv", &u8) == ESP_OK) s_cfg.rot_invert = (u8 != 0);
                if (nvs_get_u8(ph, "ui_thm",  &u8) == ESP_OK && u8 <= 1) s_cfg.ui_theme = u8;
            }
            nvs_close(ph);
            ESP_LOGI(TAG, "Migrated settings from '%s' namespace (SSID='%s')",
                     PREV_NS, s_cfg.wifi_ssid);
        }
    }

    /* Zero-touch Wi-Fi migration from desk_ai namespace if still empty */
    if (s_cfg.wifi_ssid[0] == '\0') {
        nvs_handle_t lh;
        if (nvs_open(LEGACY_NS, NVS_READONLY, &lh) == ESP_OK) {
            read_str_safe(lh, "wifi_ssid", s_cfg.wifi_ssid, sizeof(s_cfg.wifi_ssid));
            read_str_safe(lh, "wifi_pass", s_cfg.wifi_pass, sizeof(s_cfg.wifi_pass));
            nvs_close(lh);
            if (s_cfg.wifi_ssid[0] != '\0') {
                ESP_LOGI(TAG, "Migrated Wi-Fi credentials from '%s' namespace (SSID='%s')",
                         LEGACY_NS, s_cfg.wifi_ssid);
            }
        }
    }

    ESP_LOGI(TAG, "Config loaded: ssid='%s', bridge='%s', vol=%u, muted=%d, rot_inv=%d, ui_thm=%u",
             s_cfg.wifi_ssid, s_cfg.bridge_url, s_cfg.volume, s_cfg.muted ? 1 : 0,
             s_cfg.rot_invert ? 1 : 0, s_cfg.ui_theme);
    return ESP_OK;
}

void config_store_get(agent_box_config_t *out)
{
    if (!out) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_lock);
}

esp_err_t config_store_save_wifi(const char *ssid, const char *pass, const char *bridge_url)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ssid)       strlcpy(s_cfg.wifi_ssid, ssid, sizeof(s_cfg.wifi_ssid));
    if (pass)       strlcpy(s_cfg.wifi_pass, pass, sizeof(s_cfg.wifi_pass));
    if (bridge_url) strlcpy(s_cfg.bridge_url, bridge_url, sizeof(s_cfg.bridge_url));
    agent_box_config_t copy = s_cfg;
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_str(h, "wifi_ssid",  copy.wifi_ssid);
    nvs_set_str(h, "wifi_pass",  copy.wifi_pass);
    nvs_set_str(h, "bridge_url", copy.bridge_url);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t config_store_set_muted(bool muted)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.muted = muted;
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_u8(h, "muted", muted ? 1 : 0);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t config_store_set_volume(uint8_t volume)
{
    if (volume > 100) volume = 100;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.volume = volume;
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_u8(h, "volume", volume);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t config_store_set_rot_invert(bool invert)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.rot_invert = invert;
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_u8(h, "rot_inv", invert ? 1 : 0);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t config_store_set_ui_theme(uint8_t theme)
{
    if (theme > 1) theme = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.ui_theme = theme;
    xSemaphoreGive(s_lock);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    nvs_set_u8(h, "ui_thm", theme);
    err = nvs_commit(h);
    nvs_close(h);
    return err;
}

bool config_store_has_wifi(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool has = (s_cfg.wifi_ssid[0] != '\0');
    xSemaphoreGive(s_lock);
    return has;
}
