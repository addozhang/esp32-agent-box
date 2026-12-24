#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

esp_err_t board_audio_init(uint8_t initial_volume, uint8_t mic_gain_x);

/* Unified 16kHz, 16-bit signed LE, Mono interface */
int       board_audio_read(int16_t *dst, size_t samples, uint32_t timeout_ms);
int       board_audio_write(const int16_t *src, size_t samples);

/* Volume: 0..100, Mic gain multiplier: 1..16 (NS4168 SW gain / ES8311 mapped to dB) */
void      board_audio_set_volume(uint8_t vol_percent);
uint8_t   board_audio_get_volume(void);
void      board_audio_set_mic_gain_x(uint8_t gain_x);
uint8_t   board_audio_get_mic_gain_x(void);

/* Synthesized UI chimes */
void      board_audio_play_tone(int freq_hz, int duration_ms);
void      board_audio_play_chime_boot(void);
void      board_audio_play_chime_listen(void);
void      board_audio_play_chime_done(void);
void      board_audio_play_chime_tick(void);
void      board_audio_play_chime_error(void);

/* Normalized RMS level 0..100 for UI visualization */
uint8_t   board_audio_compute_level(const int16_t *pcm, size_t samples);
