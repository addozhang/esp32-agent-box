#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "audio/chime_player.h"

typedef enum {
    AGENT_IDLE = 0,
    AGENT_THINKING,
    AGENT_TOOL,
    AGENT_DONE,
    AGENT_ERROR,
} agent_status_t;

#define BUDDY_TRACE_MAX    4
#define BUDDY_MAX_SESSIONS 8

typedef struct {
    bool           wifi_ok;
    bool           ap_mode;
    char           ip_str[20];
    bool           bridge_ok;
    char           bridge_ip[20];
    bool           transport_is_usb;

    agent_status_t status;
    char           session_id[24];
    char           harness[12];
    char           workspace[32];
    char           title[96];
    char           title_bmp_sid[40];
    uint16_t       title_bmp_w;
    uint16_t       title_bmp_h;
    uint8_t        title_bmp[1600];
    char           model[28];
    char           tool[28];
    char           arg[64];
    char           summary[64];
    uint32_t       tools_count;
    uint16_t       sessions_count;
    uint16_t       running_count;
    uint16_t       active_idx;
    agent_status_t session_statuses[BUDDY_MAX_SESSIONS];
    uint32_t       elapsed_base_ms;
    int64_t        state_changed_ms;

    bool           time_synced;
    int32_t        tz_offset_s;

    bool           muted;
    char           trace[BUDDY_TRACE_MAX][64];
    uint8_t        trace_count;
    char           toast_text[28];
    int64_t        toast_until_ms;
} buddy_snapshot_t;

void buddy_state_init(bool initial_muted);
void buddy_state_get(buddy_snapshot_t *out);

void buddy_state_set_wifi(bool ok, bool ap_mode, const char *ip_str);
void buddy_state_set_bridge(bool ok, const char *bridge_ip);
void buddy_state_set_transport(bool is_usb);
void buddy_state_set_muted(bool muted);
void buddy_state_show_toast(const char *text, int64_t duration_ms);
void buddy_state_dismiss_alert(void);
void buddy_state_mark_time_synced(int32_t tz_offset_s);

/* Parses one NDJSON line from the bridge. Returns true if valid JSON. */
bool buddy_apply_json(const char *json, size_t len, chime_type_t *chime_out, bool *has_chime_out);
