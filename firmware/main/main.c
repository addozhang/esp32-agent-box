#include <math.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "app_config.h"
#include "bsp/board.h"
#include "bsp/board_lcd.h"
#include "bsp/board_audio.h"
#include "bsp/board_imu.h"
#include "bsp/board_touch.h"
#include "core/config_store.h"
#include "core/buddy_state.h"
#include "audio/chime_player.h"
#include "net/net_manager.h"
#include "ui/ui_style_b.h"
#include "ui/ui_style_d.h"

static const char *TAG = "agent_box";

void app_main(void)
{
    ESP_LOGI(TAG, "=== %s v%s (Style D Retro Dot-Matrix) ===", APP_NAME, APP_VERSION);

    ESP_ERROR_CHECK(config_store_init());
    agent_box_config_t cfg;
    config_store_get(&cfg);

    buddy_state_init(cfg.muted);

    ESP_ERROR_CHECK(board_init());
    bool imu_ok = (board_imu_init() == ESP_OK);
    bool rot_invert = cfg.rot_invert;
    float f_ax = 0.0f, f_ay = 0.0f, f_az = 0.0f;
    bool cur_rot = false;

    if (imu_ok) {
        float sx = 0.0f, sy = 0.0f, sz = 0.0f;
        int n_ok = 0;
        for (int i = 0; i < 5; i++) {
            board_imu_sample_t s;
            if (board_imu_read(&s) == ESP_OK) {
                sx += s.ax_g;
                sy += s.ay_g;
                sz += s.az_g;
                n_ok++;
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (n_ok > 0) {
            f_ax = sx / (float)n_ok;
            f_ay = sy / (float)n_ok;
            f_az = sz / (float)n_ok;
            ESP_LOGI(TAG, "IMU boot accel: ax=%.3fg ay=%.3fg az=%.3fg (rot_invert=%d)",
                     f_ax, f_ay, f_az, rot_invert ? 1 : 0);
            float vert = f_ay;
            float horiz = f_ax;
            if (fabsf(vert) > 0.50f && fabsf(vert) > fabsf(horiz) * 1.15f) {
                cur_rot = (vert > 0.0f) ^ rot_invert;
            }
        }
    }

    ESP_ERROR_CHECK(board_lcd_init());
    board_lcd_set_rotate_180(cur_rot);
    board_set_backlight(true);

    ESP_ERROR_CHECK(board_audio_init(cfg.volume, 6));
    board_set_amp_enable(true);

    if (board_touch_init() != ESP_OK) {
        ESP_LOGW(TAG, "Touch init failed or absent, continuing with physical keys");
    }

    ESP_ERROR_CHECK(chime_player_init());
    chime_player_set_muted(cfg.muted);
    chime_player_play(CHIME_BOOT, true);

    /* Render first frame immediately so screen feels responsive on boot */
    uint8_t ui_theme = cfg.ui_theme;
    buddy_snapshot_t snap;
    buddy_state_get(&snap);
    if (ui_theme == 1) ui_style_b_render(&snap, esp_timer_get_time() / 1000LL);
    else               ui_style_d_render(&snap, esp_timer_get_time() / 1000LL);
    board_lcd_flush();

    ESP_ERROR_CHECK(net_manager_start());

    bool prev_k0 = false;
    bool prev_k1 = false;
    bool prev_k2 = false;
    bool prev_touch = false;
    bool k0_long_fired = false;
    bool k1_long_fired = false;
    bool k2_long_fired = false;
    int64_t k0_down_ms = 0;
    int64_t k1_down_ms = 0;
    int64_t k2_down_ms = 0;
    int k2_last_rem = 0;
    int64_t last_key_ms = 0;
    int64_t last_imu_ms = 0;
    int64_t rot_pending_since_ms = 0;
    bool rot_pending_target = cur_rot;

    while (1) {
        int64_t t0_us = esp_timer_get_time();
        int64_t now_ms = t0_us / 1000LL;

        /* Poll IMU at ~20Hz for smooth 180-degree auto-rotation */
        if (imu_ok && (now_ms - last_imu_ms >= 50)) {
            last_imu_ms = now_ms;
            board_imu_sample_t s;
            if (board_imu_read(&s) == ESP_OK) {
                const float alpha = 0.20f;
                f_ax = f_ax * (1.0f - alpha) + s.ax_g * alpha;
                f_ay = f_ay * (1.0f - alpha) + s.ay_g * alpha;
                f_az = f_az * (1.0f - alpha) + s.az_g * alpha;

                float vert = f_ay;
                float horiz = f_ax;
                if (fabsf(vert) > 0.50f && fabsf(vert) > fabsf(horiz) * 1.15f) {
                    bool want_rot = (vert > 0.0f) ^ rot_invert;
                    if (want_rot != cur_rot) {
                        if (rot_pending_target != want_rot || rot_pending_since_ms == 0) {
                            rot_pending_target = want_rot;
                            rot_pending_since_ms = now_ms;
                        } else if (now_ms - rot_pending_since_ms >= 400) {
                            cur_rot = want_rot;
                            rot_pending_since_ms = 0;
                            board_lcd_set_rotate_180(cur_rot);
                            ESP_LOGI(TAG, "Auto-rotate => %s (ax=%.3fg ay=%.3fg az=%.3fg)",
                                     cur_rot ? "180" : "0", f_ax, f_ay, f_az);
                            chime_player_play(CHIME_TICK, false);
                            buddy_state_show_toast(cur_rot ? "ROTATE 180" : "ROTATE 0", 1100);
                        }
                    } else {
                        rot_pending_since_ms = 0;
                    }
                } else {
                    rot_pending_since_ms = 0;
                }
            }
        }

        /* Poll keys & touch (debounced ~60ms) */
        bool k0 = board_key_k0_pressed();
        bool k1 = board_key_k1_pressed();
        bool k2 = board_key_k2_pressed();

        touch_point_t tp = {0};
        bool touched = board_touch_read(&tp) && tp.pressed;
        if (touched && board_lcd_get_rotate_180()) {
            tp.x = (tp.x < LCD_WIDTH) ? (uint16_t)(LCD_WIDTH - 1 - tp.x) : 0;
            tp.y = (tp.y < LCD_HEIGHT) ? (uint16_t)(LCD_HEIGHT - 1 - tp.y) : 0;
        }

        /* K0: short press replays chime; long press (>=1200ms) flips rotation polarity */
        if (k0 && !prev_k0) {
            k0_down_ms = now_ms;
            k0_long_fired = false;
        } else if (k0 && !k0_long_fired && (now_ms - k0_down_ms >= 1200)) {
            k0_long_fired = true;
            rot_invert = !rot_invert;
            config_store_set_rot_invert(rot_invert);
            cur_rot = !cur_rot;
            rot_pending_since_ms = 0;
            board_lcd_set_rotate_180(cur_rot);
            ESP_LOGI(TAG, "K0 long-press: rot_invert=%d, rot=%s", rot_invert ? 1 : 0, cur_rot ? "180" : "0");
            chime_player_play(CHIME_TICK, false);
            buddy_state_show_toast("FLIP POLARITY", 1300);
        } else if (!k0 && prev_k0 && !k0_long_fired && (now_ms - last_key_ms > 60)) {
            last_key_ms = now_ms;
            buddy_state_get(&snap);
            if (snap.status == AGENT_ERROR) {
                chime_player_play(CHIME_ERROR, true);
            } else {
                chime_player_play(CHIME_DONE, true);
            }
            buddy_state_show_toast("K0: REPLAY CHIME", 1200);
        }

        /* K1: short press switches session; long press (>=800ms) toggles Style B / D */
        if (k1 && !prev_k1) {
            k1_down_ms = now_ms;
            k1_long_fired = false;
        } else if (k1 && !k1_long_fired && (now_ms - k1_down_ms >= 800)) {
            k1_long_fired = true;
            ui_theme = (ui_theme == 0) ? 1 : 0;
            config_store_set_ui_theme(ui_theme);
            chime_player_play(CHIME_TICK, false);
            buddy_state_show_toast(ui_theme == 1 ? "THEME: STYLE B" : "THEME: STYLE D", 1200);
        } else if (!k1 && prev_k1 && !k1_long_fired && (now_ms - last_key_ms > 60)) {
            last_key_ms = now_ms;
            chime_player_play(CHIME_TICK, false);
            bool sent = net_send_device_action("next_session");
            buddy_state_show_toast(sent ? "K1: NEXT SESSION" : "K1: BRIDGE OFFLINE", 1200);
        }

        /* K2: short press toggles mute; long press (>=3000ms) enters SoftAP Wi-Fi setup */
        if (k2 && !prev_k2) {
            k2_down_ms = now_ms;
            k2_long_fired = false;
            k2_last_rem = 0;
        } else if (k2 && !k2_long_fired) {
            int64_t held_ms = now_ms - k2_down_ms;
            if (held_ms >= 3000) {
                k2_long_fired = true;
                k2_last_rem = 0;
                net_manager_enter_ap_setup();
                chime_player_play(CHIME_TICK, false);
                buddy_state_show_toast("AP: AgentBox-Setup", 2500);
                ESP_LOGI(TAG, "K2 long-press (3s): entering SoftAP setup mode");
            } else if (held_ms >= 800 && !net_manager_is_ap_mode()) {
                int rem = (int)((3000 - held_ms + 999) / 1000);
                if (rem != k2_last_rem) {
                    k2_last_rem = rem;
                    char hint[28];
                    snprintf(hint, sizeof(hint), "HOLD K2 FOR AP (%dS)", rem);
                    buddy_state_show_toast(hint, 1100);
                }
            }
        } else if (!k2 && prev_k2 && !k2_long_fired && (now_ms - last_key_ms > 60)) {
            last_key_ms = now_ms;
            k2_last_rem = 0;
            buddy_state_get(&snap);
            bool next_muted = !snap.muted;
            buddy_state_set_muted(next_muted);
            chime_player_set_muted(next_muted);
            config_store_set_muted(next_muted);
            if (!next_muted) chime_player_play(CHIME_TICK, true);
            buddy_state_show_toast(next_muted ? "K2: AUDIO MUTED" : "K2: AUDIO ON", 1200);
        }

        if (now_ms - last_key_ms > 60) {
            if (touched && !prev_touch) {
                last_key_ms = now_ms;
                if (tp.y < 36) {
                    ui_theme = (ui_theme == 0) ? 1 : 0;
                    config_store_set_ui_theme(ui_theme);
                    chime_player_play(CHIME_TICK, false);
                    buddy_state_show_toast(ui_theme == 1 ? "THEME: STYLE B" : "THEME: STYLE D", 1200);
                } else {
                    buddy_state_get(&snap);
                    if (snap.status == AGENT_DONE || snap.status == AGENT_ERROR) {
                        buddy_state_dismiss_alert();
                        net_send_device_action("ack");
                        chime_player_play(CHIME_TICK, false);
                        buddy_state_show_toast("DISMISSED", 1000);
                    }
                }
            }
        }
        prev_k0 = k0;
        prev_k1 = k1;
        prev_k2 = k2;
        prev_touch = touched;

        buddy_state_get(&snap);
        if (ui_theme == 1) ui_style_b_render(&snap, now_ms);
        else               ui_style_d_render(&snap, now_ms);
        board_lcd_flush();

        int64_t elapsed_ms = (esp_timer_get_time() - t0_us) / 1000LL;
        int delay_ms = 33 - (int)elapsed_ms;
        if (delay_ms < 5) delay_ms = 5;
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }
}
