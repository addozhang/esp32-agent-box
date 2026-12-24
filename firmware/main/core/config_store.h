#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    char    wifi_ssid[33];
    char    wifi_pass[65];
    char    bridge_url[128];
    uint8_t volume;
    bool    muted;
    bool    rot_invert;
    uint8_t ui_theme; /* 0 = Style D (Retro Dot-Matrix), 1 = Style B (Neo-Terminal HUD) */
} agent_box_config_t;

esp_err_t config_store_init(void);
void      config_store_get(agent_box_config_t *out);
esp_err_t config_store_save_wifi(const char *ssid, const char *pass, const char *bridge_url);
esp_err_t config_store_set_muted(bool muted);
esp_err_t config_store_set_volume(uint8_t volume);
esp_err_t config_store_set_rot_invert(bool invert);
esp_err_t config_store_set_ui_theme(uint8_t theme);
bool      config_store_has_wifi(void);
