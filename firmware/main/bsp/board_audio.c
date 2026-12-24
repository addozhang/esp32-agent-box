#include "bsp/board_audio.h"
#include "bsp/board.h"
#include "app_config.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"

static const char *TAG = "bsp_audio";

static i2s_chan_handle_t        s_tx_handle  = NULL;
static i2s_chan_handle_t        s_rx_handle  = NULL;
static esp_codec_dev_handle_t   s_codec_dev  = NULL;
static SemaphoreHandle_t        s_tx_lock    = NULL;
static uint8_t                  s_volume     = 85;
static uint8_t                  s_mic_gain_x = 6;
static bool                     s_use_es8311 = false;

/* First-order DC blocker state for I2S MEMS mic */
static float s_dc_prev_x = 0.0f;
static float s_dc_prev_y = 0.0f;

static esp_err_t init_i2s_duplex(void)
{
    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 8,
        .dma_frame_num = AUDIO_FRAME_SAMPLES,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &s_tx_handle, &s_rx_handle));

    i2s_std_config_t std_cfg = {
        .clk_cfg = {
            .sample_rate_hz = AUDIO_SAMPLE_RATE,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
#if SOC_I2S_HW_VERSION_2
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
#endif
        },
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_I2S_BCLK,
            .ws   = PIN_I2S_WS,
            .dout = PIN_I2S_DOUT,
            .din  = PIN_I2S_DIN,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_tx_handle, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_rx_handle, &std_cfg));
    return ESP_OK;
}

esp_err_t board_audio_init(uint8_t initial_volume, uint8_t mic_gain_x)
{
    s_volume     = (initial_volume > 100) ? 100 : initial_volume;
    s_mic_gain_x = (mic_gain_x < 1) ? 1 : (mic_gain_x > 16 ? 16 : mic_gain_x);
    s_tx_lock    = xSemaphoreCreateMutex();
    s_use_es8311 = (board_get_audio_codec_type() == BOARD_AUDIO_CODEC_ES8311);

    ESP_ERROR_CHECK(init_i2s_duplex());

    if (s_use_es8311) {
        ESP_LOGI(TAG, "Initializing ES8311 codec (no-MCLK, 16kHz mono)...");
        audio_codec_i2s_cfg_t i2s_cfg = {
            .port = I2S_NUM_0,
            .rx_handle = s_rx_handle,
            .tx_handle = s_tx_handle,
        };
        const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);

        audio_codec_i2c_cfg_t i2c_cfg = {
            .port = I2C_NUM_0,
            .addr = ES8311_CODEC_DEFAULT_ADDR,
            .bus_handle = board_get_i2c_bus(),
        };
        const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);

        uint8_t rst = 0x1F;
        ctrl_if->write_reg(ctrl_if, 0x00, 1, &rst, 1);
        vTaskDelay(pdMS_TO_TICKS(5));

        const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();

        es8311_codec_cfg_t es_cfg = {
            .ctrl_if = ctrl_if,
            .gpio_if = gpio_if,
            .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
            .pa_pin = -1,
            .use_mclk = false,
            .hw_gain = {
                .pa_voltage = 5.0f,
                .codec_dac_voltage = 3.3f,
            },
        };
        const audio_codec_if_t *codec_if = es8311_codec_new(&es_cfg);
        if (!codec_if) {
            ESP_LOGE(TAG, "es8311_codec_new failed");
            return ESP_FAIL;
        }

        esp_codec_dev_cfg_t dev_cfg = {
            .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
            .codec_if = codec_if,
            .data_if = data_if,
        };
        s_codec_dev = esp_codec_dev_new(&dev_cfg);
        if (!s_codec_dev) {
            ESP_LOGE(TAG, "esp_codec_dev_new failed");
            return ESP_FAIL;
        }

        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 1,
            .channel_mask = 0,
            .sample_rate = AUDIO_SAMPLE_RATE,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(s_codec_dev, &fs));
        board_audio_set_mic_gain_x(s_mic_gain_x);
        board_audio_set_volume(s_volume);
    } else {
        ESP_LOGI(TAG, "Initializing NS4168 direct I2S duplex (%dHz, vol=%u%%, mic=%ux)...",
                 AUDIO_SAMPLE_RATE, s_volume, s_mic_gain_x);
        ESP_ERROR_CHECK(i2s_channel_enable(s_tx_handle));
        ESP_ERROR_CHECK(i2s_channel_enable(s_rx_handle));
    }

    board_set_amp_enable(true);
    return ESP_OK;
}

int board_audio_read(int16_t *dst, size_t samples, uint32_t timeout_ms)
{
    if (!dst || samples == 0) return 0;

    if (s_use_es8311) {
        if (!s_codec_dev) return 0;
        if (esp_codec_dev_read(s_codec_dev, dst, samples * sizeof(int16_t)) == ESP_CODEC_DEV_OK) {
            return (int)samples;
        }
        return 0;
    } else {
        int16_t tmp[AUDIO_FRAME_SAMPLES * 2];
        size_t done = 0;
        float gain = (float)s_mic_gain_x;

        while (done < samples) {
            size_t chunk = samples - done;
            if (chunk > AUDIO_FRAME_SAMPLES) chunk = AUDIO_FRAME_SAMPLES;
            size_t bytes_read = 0;
            esp_err_t err = i2s_channel_read(s_rx_handle, tmp, chunk * 2 * sizeof(int16_t),
                                             &bytes_read, pdMS_TO_TICKS(timeout_ms));
            if (err != ESP_OK || bytes_read == 0) break;
            size_t frames = bytes_read / (2 * sizeof(int16_t));
            for (size_t i = 0; i < frames; i++) {
                int16_t l = tmp[i * 2];
                int16_t r = tmp[i * 2 + 1];
                float x = (float)((abs(l) >= abs(r)) ? l : r);

                /* High-pass DC blocker (fc ~ 12Hz @ 16kHz) */
                float y = x - s_dc_prev_x + 0.995f * s_dc_prev_y;
                s_dc_prev_x = x;
                s_dc_prev_y = y;

                /* Apply software mic gain with smooth soft-clipping */
                float scaled = (y * gain) / 32768.0f;
                if (scaled > 1.0f || scaled < -1.0f) {
                    scaled = tanhf(scaled);
                }
                dst[done + i] = (int16_t)(scaled * 32767.0f);
            }
            done += frames;
        }
        return (int)done;
    }
}

int board_audio_write(const int16_t *src, size_t samples)
{
    if (!src || samples == 0) return 0;

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    int written_samples = 0;

    if (s_use_es8311) {
        if (s_codec_dev &&
            esp_codec_dev_write(s_codec_dev, (void *)src, samples * sizeof(int16_t)) == ESP_CODEC_DEV_OK) {
            written_samples = (int)samples;
        }
    } else {
        int16_t stereo[AUDIO_FRAME_SAMPLES * 2];
        /* Clean, distortion-free perceptual volume curve (max 1.0x, zero hard clipping) */
        float norm = (float)s_volume / 100.0f;
        float gain = (s_volume == 0) ? 0.0f : powf(norm, 1.5f);

        size_t offset = 0;
        while (offset < samples) {
            size_t chunk = samples - offset;
            if (chunk > AUDIO_FRAME_SAMPLES) chunk = AUDIO_FRAME_SAMPLES;
            for (size_t i = 0; i < chunk; i++) {
                float v = (float)src[offset + i] * gain;
                if (v > 32767.0f)  v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                int16_t s = (int16_t)v;
                stereo[i * 2]     = s;
                stereo[i * 2 + 1] = s;
            }
            size_t bytes_written = 0;
            if (i2s_channel_write(s_tx_handle, stereo, chunk * 2 * sizeof(int16_t),
                                  &bytes_written, portMAX_DELAY) != ESP_OK) {
                break;
            }
            written_samples += (int)(bytes_written / (2 * sizeof(int16_t)));
            offset += chunk;
        }
    }

    xSemaphoreGive(s_tx_lock);
    return written_samples;
}

void board_audio_set_volume(uint8_t vol_percent)
{
    if (vol_percent > 100) vol_percent = 100;
    s_volume = vol_percent;
    if (s_use_es8311 && s_codec_dev) {
        esp_codec_dev_set_out_vol(s_codec_dev, s_volume);
    }
}

uint8_t board_audio_get_volume(void)
{
    return s_volume;
}

void board_audio_set_mic_gain_x(uint8_t gain_x)
{
    if (gain_x < 1) gain_x = 1;
    if (gain_x > 16) gain_x = 16;
    s_mic_gain_x = gain_x;
    if (s_use_es8311 && s_codec_dev) {
        /* Map 1..16 -> 12..42 dB */
        float db = 12.0f + ((float)(gain_x - 1) / 15.0f) * 30.0f;
        esp_codec_dev_set_in_gain(s_codec_dev, db);
    }
}

uint8_t board_audio_get_mic_gain_x(void)
{
    return s_mic_gain_x;
}

void board_audio_play_tone(int freq_hz, int duration_ms)
{
    if (duration_ms <= 0 || freq_hz <= 0 || s_volume == 0) return;
    int total = (AUDIO_SAMPLE_RATE * duration_ms) / 1000;
    int fade  = AUDIO_SAMPLE_RATE / 100;
    if (fade * 2 > total) fade = total / 2;

    int16_t buf[AUDIO_FRAME_SAMPLES];
    float phase_step = 2.0f * (float)M_PI * (float)freq_hz / (float)AUDIO_SAMPLE_RATE;
    float amp = 14000.0f;

    int idx = 0;
    while (idx < total) {
        int chunk = total - idx;
        if (chunk > AUDIO_FRAME_SAMPLES) chunk = AUDIO_FRAME_SAMPLES;
        for (int i = 0; i < chunk; i++) {
            int n = idx + i;
            float env = 1.0f;
            if (n < fade) env = (float)n / (float)fade;
            else if (n > total - fade) env = (float)(total - n) / (float)fade;
            buf[i] = (int16_t)(sinf(phase_step * (float)n) * amp * env);
        }
        board_audio_write(buf, (size_t)chunk);
        idx += chunk;
    }
}

void board_audio_play_chime_boot(void)
{
    board_audio_play_tone(587, 85);  /* D5 */
    board_audio_play_tone(880, 130); /* A5 */
}

void board_audio_play_chime_listen(void)
{
    board_audio_play_tone(660, 55);
    board_audio_play_tone(990, 80);
}

void board_audio_play_chime_done(void)
{
    board_audio_play_tone(880, 55);
    board_audio_play_tone(587, 80);
}

void board_audio_play_chime_tick(void)
{
    board_audio_play_tone(1046, 35);
}

void board_audio_play_chime_error(void)
{
    board_audio_play_tone(330, 90);
    board_audio_play_tone(247, 130);
}

uint8_t board_audio_compute_level(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0) return 0;
    uint64_t sum = 0;
    for (size_t i = 0; i < samples; i++) {
        int32_t v = pcm[i];
        sum += (uint64_t)(v * v);
    }
    float rms = sqrtf((float)sum / (float)samples);
    float lvl = (rms - 45.0f) / 55.0f;
    if (lvl < 0.0f) lvl = 0.0f;
    if (lvl > 100.0f) lvl = 100.0f;
    return (uint8_t)lvl;
}
