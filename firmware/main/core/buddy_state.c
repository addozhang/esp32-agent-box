#include "core/buddy_state.h"

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "mbedtls/base64.h"

static const char *TAG = "buddy_state";

static buddy_snapshot_t  s_snap;
static SemaphoreHandle_t s_lock = NULL;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000LL;
}

static agent_status_t parse_status(const char *s)
{
    if (!s) return AGENT_IDLE;
    if (strcmp(s, "thinking") == 0) return AGENT_THINKING;
    if (strcmp(s, "tool") == 0)     return AGENT_TOOL;
    if (strcmp(s, "done") == 0)     return AGENT_DONE;
    if (strcmp(s, "error") == 0)    return AGENT_ERROR;
    return AGENT_IDLE;
}

static void sync_wall_clock(int64_t epoch_s, int32_t tz_offset_s)
{
    if (epoch_s < 1700000000LL) return;
    struct timeval tv = {
        .tv_sec = (time_t)epoch_s,
        .tv_usec = 0,
    };
    settimeofday(&tv, NULL);
    /* Store tz_offset_s; we apply it directly when formatting localtime with gmtime_r. */
    s_snap.tz_offset_s = tz_offset_s;
    s_snap.time_synced = true;
}

void buddy_state_init(bool initial_muted)
{
    s_lock = xSemaphoreCreateMutex();
    memset(&s_snap, 0, sizeof(s_snap));
    strlcpy(s_snap.ip_str, "0.0.0.0", sizeof(s_snap.ip_str));
    strlcpy(s_snap.workspace, "standby", sizeof(s_snap.workspace));
    strlcpy(s_snap.summary, "WAITING HOOK", sizeof(s_snap.summary));
    s_snap.status           = AGENT_IDLE;
    s_snap.tz_offset_s      = 8 * 3600; /* default CST UTC+8 */
    s_snap.muted            = initial_muted;
    s_snap.state_changed_ms = now_ms();
}

void buddy_state_get(buddy_snapshot_t *out)
{
    if (!out) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_snap;
    xSemaphoreGive(s_lock);
}

void buddy_state_set_wifi(bool ok, bool ap_mode, const char *ip_str)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.wifi_ok = ok;
    s_snap.ap_mode = ap_mode;
    if (ip_str) strlcpy(s_snap.ip_str, ip_str, sizeof(s_snap.ip_str));
    xSemaphoreGive(s_lock);
}

void buddy_state_set_bridge(bool ok, const char *bridge_ip)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.bridge_ok = ok;
    if (bridge_ip) strlcpy(s_snap.bridge_ip, bridge_ip, sizeof(s_snap.bridge_ip));
    xSemaphoreGive(s_lock);
}

void buddy_state_set_transport(bool is_usb)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.transport_is_usb = is_usb;
    xSemaphoreGive(s_lock);
}

void buddy_state_set_muted(bool muted)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.muted = muted;
    xSemaphoreGive(s_lock);
}

void buddy_state_show_toast(const char *text, int64_t duration_ms)
{
    if (!text) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    strlcpy(s_snap.toast_text, text, sizeof(s_snap.toast_text));
    s_snap.toast_until_ms = now_ms() + duration_ms;
    xSemaphoreGive(s_lock);
}

void buddy_state_dismiss_alert(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_snap.status == AGENT_DONE || s_snap.status == AGENT_ERROR) {
        s_snap.status = AGENT_IDLE;
        s_snap.tool[0] = '\0';
        s_snap.arg[0] = '\0';
        strlcpy(s_snap.summary, "STANDBY", sizeof(s_snap.summary));
        s_snap.state_changed_ms = now_ms();
    }
    xSemaphoreGive(s_lock);
}

void buddy_state_mark_time_synced(int32_t tz_offset_s)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_snap.time_synced = true;
    s_snap.tz_offset_s = tz_offset_s;
    xSemaphoreGive(s_lock);
}

static void push_trace_line(const char *msg)
{
    if (!msg || msg[0] == '\0') return;
    time_t shifted = time(NULL) + (time_t)s_snap.tz_offset_s;
    struct tm tm_info;
    gmtime_r(&shifted, &tm_info);

    char full[128];
    snprintf(full, sizeof(full), "%02d:%02d %.110s", tm_info.tm_hour, tm_info.tm_min, msg);

    /* Deduplicate identical consecutive lines */
    if (s_snap.trace_count > 0 && strncmp(s_snap.trace[s_snap.trace_count - 1], full, sizeof(s_snap.trace[0]) - 1) == 0) {
        return;
    }

    if (s_snap.trace_count < BUDDY_TRACE_MAX) {
        strlcpy(s_snap.trace[s_snap.trace_count], full, sizeof(s_snap.trace[0]));
        s_snap.trace_count++;
    } else {
        for (int i = 0; i < BUDDY_TRACE_MAX - 1; i++) {
            strlcpy(s_snap.trace[i], s_snap.trace[i + 1], sizeof(s_snap.trace[0]));
        }
        strlcpy(s_snap.trace[BUDDY_TRACE_MAX - 1], full, sizeof(s_snap.trace[0]));
    }
}

static void record_status_trace(agent_status_t prev_status)
{
    char body[112];
    switch (s_snap.status) {
    case AGENT_THINKING:
        snprintf(body, sizeof(body), "think  %s", s_snap.arg[0] ? s_snap.arg : "planning...");
        push_trace_line(body);
        break;
    case AGENT_TOOL:
        if (s_snap.tool[0] && s_snap.arg[0]) {
            snprintf(body, sizeof(body), "%s %s", s_snap.tool, s_snap.arg);
        } else {
            strlcpy(body, s_snap.tool[0] ? s_snap.tool : "tool", sizeof(body));
        }
        push_trace_line(body);
        break;
    case AGENT_DONE:
        snprintf(body, sizeof(body), "done   %s", s_snap.summary[0] ? s_snap.summary : "NO_TOOL_CALL");
        push_trace_line(body);
        break;
    case AGENT_ERROR:
        snprintf(body, sizeof(body), "error  %s", s_snap.summary[0] ? s_snap.summary : "ERROR");
        push_trace_line(body);
        break;
    case AGENT_IDLE:
        if (prev_status != AGENT_IDLE) {
            push_trace_line("idle   standby");
        }
        break;
    }
}

static void copy_json_str(cJSON *obj, const char *key, char *dst, size_t max_len)
{
    cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(item) && item->valuestring) {
        strlcpy(dst, item->valuestring, max_len);
    }
}

bool buddy_apply_json(const char *json, size_t len, chime_type_t *chime_out, bool *has_chime_out)
{
    if (has_chime_out) *has_chime_out = false;
    if (!json || len == 0) return false;

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) {
        ESP_LOGW(TAG, "Failed to parse JSON frame");
        return false;
    }

    cJSON *type_item = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type_item) || !type_item->valuestring) {
        cJSON_Delete(root);
        return false;
    }
    const char *type = type_item->valuestring;

    cJSON *ts_item = cJSON_GetObjectItemCaseSensitive(root, "ts");
    cJSON *tz_item = cJSON_GetObjectItemCaseSensitive(root, "tz_offset_s");

    xSemaphoreTake(s_lock, portMAX_DELAY);

    if (cJSON_IsNumber(ts_item)) {
        int32_t tz = cJSON_IsNumber(tz_item) ? (int32_t)tz_item->valuedouble : s_snap.tz_offset_s;
        sync_wall_clock((int64_t)ts_item->valuedouble, tz);
    }

    if (strcmp(type, "hello") == 0) {
        ESP_LOGI(TAG, "Bridge hello received");
    } else if (strcmp(type, "state_update") == 0) {
        cJSON *st_item = cJSON_GetObjectItemCaseSensitive(root, "status");
        agent_status_t next = cJSON_IsString(st_item) ? parse_status(st_item->valuestring) : AGENT_IDLE;
        char prev_title[96];
        strlcpy(prev_title, s_snap.title, sizeof(prev_title));
        agent_status_t prev_status = s_snap.status;
        s_snap.status = next;
        copy_json_str(root, "session_id", s_snap.session_id, sizeof(s_snap.session_id));
        s_snap.harness[0] = '\0';
        copy_json_str(root, "harness",    s_snap.harness,    sizeof(s_snap.harness));
        copy_json_str(root, "workspace",  s_snap.workspace,  sizeof(s_snap.workspace));
        copy_json_str(root, "title",      s_snap.title,      sizeof(s_snap.title));
        copy_json_str(root, "model",      s_snap.model,      sizeof(s_snap.model));
        copy_json_str(root, "tool",       s_snap.tool,       sizeof(s_snap.tool));
        copy_json_str(root, "arg",        s_snap.arg,        sizeof(s_snap.arg));
        copy_json_str(root, "summary",    s_snap.summary,    sizeof(s_snap.summary));

        record_status_trace(prev_status);

        bool is_ascii = true;
        for (const unsigned char *p = (const unsigned char *)s_snap.title; *p; p++) {
            if (*p >= 0x80) { is_ascii = false; break; }
        }
        if (is_ascii || strcmp(s_snap.session_id, s_snap.title_bmp_sid) != 0 || strcmp(prev_title, s_snap.title) != 0) {
            s_snap.title_bmp_w = 0;
            s_snap.title_bmp_h = 0;
        }

        cJSON *tc = cJSON_GetObjectItemCaseSensitive(root, "tools_count");
        if (cJSON_IsNumber(tc)) s_snap.tools_count = (uint32_t)tc->valuedouble;
        cJSON *sc = cJSON_GetObjectItemCaseSensitive(root, "sessions_count");
        if (cJSON_IsNumber(sc)) s_snap.sessions_count = (uint16_t)sc->valuedouble;
        cJSON *rc_item = cJSON_GetObjectItemCaseSensitive(root, "running_count");
        if (cJSON_IsNumber(rc_item)) s_snap.running_count = (uint16_t)rc_item->valuedouble;
        cJSON *ai = cJSON_GetObjectItemCaseSensitive(root, "active_idx");
        if (cJSON_IsNumber(ai)) s_snap.active_idx = (uint16_t)ai->valuedouble;
        if (s_snap.active_idx < BUDDY_MAX_SESSIONS) {
            s_snap.session_statuses[s_snap.active_idx] = next;
        }
        cJSON *el = cJSON_GetObjectItemCaseSensitive(root, "elapsed_ms");
        if (cJSON_IsNumber(el)) s_snap.elapsed_base_ms = (uint32_t)el->valuedouble;

        s_snap.state_changed_ms = now_ms();
    } else if (strcmp(type, "title_bitmap") == 0) {
        cJSON *w_item   = cJSON_GetObjectItemCaseSensitive(root, "w");
        cJSON *h_item   = cJSON_GetObjectItemCaseSensitive(root, "h");
        cJSON *b64_item = cJSON_GetObjectItemCaseSensitive(root, "b64");
        if (cJSON_IsNumber(w_item) && cJSON_IsNumber(h_item) && cJSON_IsString(b64_item) && b64_item->valuestring) {
            int w = (int)w_item->valuedouble;
            int h = (int)h_item->valuedouble;
            size_t b64_len = strlen(b64_item->valuestring);
            size_t expected = (size_t)((w + 7) / 8) * (size_t)h;
            if (w > 0 && w <= 640 && h > 0 && h <= 20 && expected <= sizeof(s_snap.title_bmp)) {
                size_t out_len = 0;
                int rc = mbedtls_base64_decode(
                    s_snap.title_bmp, sizeof(s_snap.title_bmp), &out_len,
                    (const unsigned char *)b64_item->valuestring, b64_len);
                if (rc == 0 && out_len >= expected) {
                    s_snap.title_bmp_w = (uint16_t)w;
                    s_snap.title_bmp_h = (uint16_t)h;
                    copy_json_str(root, "session_id", s_snap.title_bmp_sid, sizeof(s_snap.title_bmp_sid));
                    ESP_LOGI(TAG, "Title bitmap loaded: %dx%d (%u bytes)", w, h, (unsigned)out_len);
                }
            }
        }
    } else if (strcmp(type, "sessions_sync") == 0) {
        cJSON *ai = cJSON_GetObjectItemCaseSensitive(root, "active_idx");
        if (cJSON_IsNumber(ai)) s_snap.active_idx = (uint16_t)ai->valuedouble;
        cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "sessions");
        uint16_t computed_running = 0;
        if (cJSON_IsArray(arr)) {
            int cnt = cJSON_GetArraySize(arr);
            if (cnt < 0) cnt = 0;
            s_snap.sessions_count = (uint16_t)cnt;
            for (int i = 0; i < cnt && i < BUDDY_MAX_SESSIONS; i++) {
                cJSON *item = cJSON_GetArrayItem(arr, i);
                cJSON *st = cJSON_GetObjectItemCaseSensitive(item, "status");
                agent_status_t ast = cJSON_IsString(st) ? parse_status(st->valuestring) : AGENT_IDLE;
                s_snap.session_statuses[i] = ast;
                if (ast == AGENT_THINKING || ast == AGENT_TOOL) {
                    computed_running++;
                }
            }
        }
        cJSON *rc_item = cJSON_GetObjectItemCaseSensitive(root, "running_count");
        if (cJSON_IsNumber(rc_item)) s_snap.running_count = (uint16_t)rc_item->valuedouble;
        else s_snap.running_count = computed_running;
    } else if (strcmp(type, "event_alert") == 0) {
        cJSON *kind_item = cJSON_GetObjectItemCaseSensitive(root, "kind");
        if (cJSON_IsString(kind_item) && kind_item->valuestring) {
            if (strcmp(kind_item->valuestring, "done") == 0) {
                s_snap.status = AGENT_DONE;
                if (chime_out && has_chime_out) {
                    *chime_out = CHIME_DONE;
                    *has_chime_out = true;
                }
            } else if (strcmp(kind_item->valuestring, "error") == 0) {
                s_snap.status = AGENT_ERROR;
                if (chime_out && has_chime_out) {
                    *chime_out = CHIME_ERROR;
                    *has_chime_out = true;
                }
            }
            copy_json_str(root, "summary", s_snap.summary, sizeof(s_snap.summary));
            s_snap.state_changed_ms = now_ms();
        }
    } else if (strcmp(type, "heartbeat") == 0) {
        /* clock already synced above */
    }

    xSemaphoreGive(s_lock);
    cJSON_Delete(root);
    return true;
}
