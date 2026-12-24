#include "audio/chime_player.h"
#include "app_config.h"
#include "bsp/board_audio.h"

#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "chime_player";

static QueueHandle_t s_queue = NULL;
static volatile bool s_muted = false;

static void play_warm_note(int freq_hz, int duration_ms, float peak_amp, bool add_harmonic)
{
    if (duration_ms <= 0) return;
    int total = (AUDIO_SAMPLE_RATE * duration_ms) / 1000;
    if (total & 1) total += 1; /* strictly even sample count */

    int attack = (AUDIO_SAMPLE_RATE * 10) / 1000; /* 10ms soft attack */
    if (attack > total / 3) attack = total / 3;

    int16_t buf[AUDIO_FRAME_SAMPLES];
    float step = 2.0f * (float)M_PI * (float)freq_hz / (float)AUDIO_SAMPLE_RATE;

    int idx = 0;
    while (idx < total) {
        int chunk = total - idx;
        if (chunk > AUDIO_FRAME_SAMPLES) chunk = AUDIO_FRAME_SAMPLES;
        for (int i = 0; i < chunk; i++) {
            int n = idx + i;
            float env;
            if (n < attack) {
                env = (float)n / (float)attack;
            } else {
                float u = (float)(n - attack) / (float)(total - attack + 1);
                env = expf(-3.2f * u) * (1.0f - u * 0.25f);
            }

            float sig = 0.0f;
            if (freq_hz > 0) {
                float p = step * (float)n;
                sig = sinf(p);
                if (add_harmonic) {
                    sig = sig * 0.84f + sinf(p * 2.0f) * 0.16f;
                }
            }
            float sample = tanhf(sig * env * 1.1f) * peak_amp;
            if (sample > 14000.0f)  sample = 14000.0f;
            if (sample < -14000.0f) sample = -14000.0f;
            buf[i] = (int16_t)sample;
        }
        board_audio_write(buf, (size_t)chunk);
        idx += chunk;
    }
}

static void play_sequence(chime_type_t type)
{
    switch (type) {
    case CHIME_BOOT:
        play_warm_note(784,  65, 11500.0f, true);  /* G5 */
        play_warm_note(1047, 105, 12500.0f, true); /* C6 */
        break;
    case CHIME_DONE:
        /* C6 -> E6 -> G6 pleasant ascending triad (NS4168 friendly >220Hz) */
        play_warm_note(1047, 90,  12500.0f, true);
        play_warm_note(1319, 95,  13000.0f, true);
        play_warm_note(1568, 185, 13500.0f, true);
        break;
    case CHIME_ERROR:
        /* A4 -> E4 gentle descending two-tone alert */
        play_warm_note(440, 115, 13500.0f, true);
        play_warm_note(0,   35,  0.0f,     false);
        play_warm_note(330, 210, 13500.0f, true);
        break;
    case CHIME_TICK:
        play_warm_note(1175, 25, 9000.0f, false);
        break;
    default:
        break;
    }
}

static void chime_task(void *arg)
{
    (void)arg;
    chime_type_t c;
    while (xQueueReceive(s_queue, &c, portMAX_DELAY) == pdTRUE) {
        play_sequence(c);
    }
}

esp_err_t chime_player_init(void)
{
    s_queue = xQueueCreate(8, sizeof(chime_type_t));
    if (!s_queue) return ESP_ERR_NO_MEM;
    xTaskCreate(chime_task, "chime_task", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "Chime player ready (24kHz soft-limited synth)");
    return ESP_OK;
}

void chime_player_set_muted(bool muted)
{
    s_muted = muted;
}

void chime_player_play(chime_type_t chime, bool force)
{
    if (!s_queue) return;
    if (s_muted && !force) return;
    xQueueSend(s_queue, &chime, 0);
}
