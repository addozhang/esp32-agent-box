#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef enum {
    CHIME_BOOT = 0,
    CHIME_DONE,
    CHIME_ERROR,
    CHIME_TICK,
} chime_type_t;

esp_err_t chime_player_init(void);
void      chime_player_play(chime_type_t chime, bool force);
void      chime_player_set_muted(bool muted);
