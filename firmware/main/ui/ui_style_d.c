#include "ui/ui_style_d.h"
#include "ui/ui_gfx.h"
#include "app_config.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ==================== Style D Palette (Warm Amber Retro LED Matrix) ==================== */
#define C_BG            RGB565(0x0B, 0x09, 0x07)
#define C_GRID_DOT      RGB565(0x1B, 0x16, 0x0F)
#define C_PANEL_BG      RGB565(0x17, 0x12, 0x0C)
#define C_LED_OFF       RGB565(0x26, 0x1E, 0x13)
#define C_AMBER_DIM     RGB565(0x78, 0x35, 0x0F)
#define C_AMBER_MID     RGB565(0xD9, 0x77, 0x06)
#define C_AMBER         RGB565(0xF5, 0x9E, 0x0B)
#define C_AMBER_BRIGHT  RGB565(0xFB, 0xBF, 0x24)
#define C_CREAM         RGB565(0xFE, 0xF3, 0xC7)
#define C_BORDER_DIM    RGB565(0x45, 0x2A, 0x10)
#define C_CYAN          RGB565(0x38, 0xBD, 0xF8)
#define C_GREEN         RGB565(0x4A, 0xDE, 0x80)
#define C_VIOLET        RGB565(0xA7, 0x8B, 0xFA)
#define C_RED           RGB565(0xF8, 0x71, 0x71)
#define C_WHITE         RGB565(0xF8, 0xFA, 0xFC)

/* 3x5 LED Dot-Matrix Digit Font */
static const char *DIGIT_3X5[10][5] = {
    { "111", "101", "101", "101", "111" },
    { "010", "110", "010", "010", "111" },
    { "111", "001", "111", "100", "111" },
    { "111", "001", "111", "001", "111" },
    { "101", "101", "111", "001", "001" },
    { "111", "100", "111", "001", "111" },
    { "111", "100", "111", "101", "111" },
    { "111", "001", "001", "010", "010" },
    { "111", "101", "111", "101", "111" },
    { "111", "101", "111", "001", "111" },
};

static const char *WEEKDAYS[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };

static char    s_last_title[96];
static int64_t s_title_scroll_ms = 0;
static char    s_last_tool_line[128];
static int64_t s_tool_scroll_ms = 0;

static void get_local_tm(const buddy_snapshot_t *snap, struct tm *out_tm)
{
    time_t now_utc = time(NULL);
    time_t shifted = now_utc + (time_t)snap->tz_offset_s;
    gmtime_r(&shifted, out_tm);
}

static uint16_t status_color(agent_status_t st)
{
    switch (st) {
    case AGENT_THINKING: return C_CYAN;
    case AGENT_TOOL:     return C_AMBER_BRIGHT;
    case AGENT_DONE:     return C_GREEN;
    case AGENT_ERROR:    return C_RED;
    default:             return C_AMBER;
    }
}

static void format_harness_tag(const char *harness, char *out, size_t max_len)
{
    if (!out || max_len == 0) return;
    out[0] = '\0';
    if (!harness || harness[0] == '\0') return;

    if (strcmp(harness, "agy") == 0 || strcmp(harness, "antigravity") == 0) {
        strlcpy(out, "AGY", max_len);
    } else if (strcmp(harness, "dsh") == 0 || strcmp(harness, "deepseek") == 0) {
        strlcpy(out, "DSH", max_len);
    } else if (strcmp(harness, "claude") == 0 || strcmp(harness, "claude-code") == 0 || strcmp(harness, "cld") == 0) {
        strlcpy(out, "CLD", max_len);
    } else if (strcmp(harness, "codex") == 0 || strcmp(harness, "cdx") == 0) {
        strlcpy(out, "CDX", max_len);
    } else {
        size_t j = 0;
        for (size_t i = 0; harness[i] != '\0' && j < 4 && j + 1 < max_len; i++) {
            char c = harness[i];
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
                out[j++] = c;
            }
        }
        out[j] = '\0';
    }
}

static uint16_t harness_badge_color(const char *tag)
{
    if (strcmp(tag, "AGY") == 0) return C_AMBER;
    if (strcmp(tag, "DSH") == 0) return C_CYAN;
    if (strcmp(tag, "CLD") == 0) return C_VIOLET;
    if (strcmp(tag, "CDX") == 0) return C_GREEN;
    return C_CREAM;
}

static const char *status_banner(agent_status_t st)
{
    switch (st) {
    case AGENT_THINKING: return "THINKING";
    case AGENT_TOOL:     return "RUNNING";
    case AGENT_DONE:     return "DONE!";
    case AGENT_ERROR:    return "ERR!";
    default:             return "STANDBY";
    }
}

static void draw_dot_digit(int d, int ox, int oy, int cell, int r, uint16_t on_col)
{
    if (d < 0 || d > 9) return;
    for (int row = 0; row < 5; row++) {
        for (int col = 0; col < 3; col++) {
            uint16_t c = (DIGIT_3X5[d][row][col] == '1') ? on_col : C_LED_OFF;
            gfx_fill_circle(ox + col * cell + cell / 2, oy + row * cell + cell / 2, r, c);
        }
    }
}

static void draw_dot_colon(int ox, int oy, int cell, int r, bool on)
{
    uint16_t c = on ? C_AMBER : C_LED_OFF;
    gfx_fill_circle(ox + cell / 2, oy + 1 * cell + cell / 2, r, c);
    gfx_fill_circle(ox + cell / 2, oy + 3 * cell + cell / 2, r, c);
}

static void draw_top_bar(const buddy_snapshot_t *snap)
{
    /* Wi-Fi or USB badge */
    uint16_t link_col = snap->bridge_ok ? C_AMBER_MID
                      : snap->wifi_ok   ? C_AMBER_DIM
                      : snap->ap_mode   ? C_CYAN
                                        : C_RED;

    if (!snap->transport_is_usb) {
        int cx = 18, cy = 20;
        gfx_fill_circle(cx, cy, 1, link_col);
        /* Tiny Wi-Fi arcs approximated cleanly */
        for (int a = -45; a <= 45; a += 15) {
            float rad = (float)a * 3.14159f / 180.0f;
            gfx_fill_rect(cx + (int)(sinf(rad) * 4.5f), cy - (int)(cosf(rad) * 4.5f), 2, 2, link_col);
            gfx_fill_rect(cx + (int)(sinf(rad) * 8.0f), cy - (int)(cosf(rad) * 8.0f), 2, 2, link_col);
        }
    } else {
        gfx_fill_rect(14, 12, 10, 8, link_col);
        gfx_fill_rect(17, 10, 4, 2, link_col);
    }

    if (snap->muted) {
        gfx_draw_circle_ring(36, 16, 4, C_RED);
        gfx_draw_line(33, 19, 39, 13, C_RED);
    }

    /* Session status dots centered at x=96 (x=56..136) to leave room for workspace label */
    int dot_count = snap->sessions_count;
    if (dot_count > 6) dot_count = 6;
    if (dot_count > 0) {
        int span = (dot_count - 1) * 14;
        int start_x = 96 - span / 2;
        for (int i = 0; i < dot_count; i++) {
            int dx = start_x + i * 14;
            agent_status_t ast = (i < BUDDY_MAX_SESSIONS) ? snap->session_statuses[i] : AGENT_IDLE;
            uint16_t dc = (ast == AGENT_THINKING) ? C_CYAN
                        : (ast == AGENT_TOOL)     ? C_AMBER_BRIGHT
                        : (ast == AGENT_DONE)     ? C_GREEN
                        : (ast == AGENT_ERROR)    ? C_RED
                                                  : RGB565(0x4A, 0x3A, 0x24);
            gfx_fill_circle(dx, 16, 3, dc);
            if (i == (int)snap->active_idx) {
                gfx_draw_circle_ring(dx, 16, 5, C_WHITE);
            }
        }
    }

    bool show_ws = (snap->status != AGENT_IDLE) && !snap->ap_mode
                && snap->workspace[0] != '\0'
                && strcmp(snap->workspace, "standby") != 0;
    const char *right_label = show_ws ? snap->workspace : "AGENT BOX";
    uint16_t right_col = show_ws ? C_AMBER_MID : C_AMBER_DIM;
    int w = gfx_measure_text(right_label, 1);
    int rx = 228 - w;
    if (rx < 142) rx = 142;
    gfx_draw_text_clipped(rx, 13, 142, 228, right_label, 1, right_col);
}

static void draw_idle_clock(const buddy_snapshot_t *snap, int64_t now_ms, float t)
{
    struct tm tm_info;
    get_local_tm(snap, &tm_info);

    char header[48];
    if (snap->time_synced) {
        snprintf(header, sizeof(header), "%04d-%02d-%02d %s  STANDBY",
                 tm_info.tm_year + 1900, tm_info.tm_mon + 1, tm_info.tm_mday,
                 WEEKDAYS[tm_info.tm_wday % 7]);
    } else {
        strlcpy(header, "SYNCING CLOCK...  STANDBY", sizeof(header));
    }
    gfx_draw_text_center(46, header, 1, C_AMBER_DIM);

    /* Big 3x5 LED Dot-Matrix HH:MM */
    const int cell = 13;
    const int r    = 5;
    const int gap  = 8;
    const int total_w = 4 * (3 * cell) + cell + 4 * gap;
    int x = (LCD_WIDTH - total_w) / 2;
    int y = 86;

    int hh = tm_info.tm_hour;
    int mm = tm_info.tm_min;
    draw_dot_digit(hh / 10, x, y, cell, r, C_AMBER_BRIGHT); x += 3 * cell + gap;
    draw_dot_digit(hh % 10, x, y, cell, r, C_AMBER_BRIGHT); x += 3 * cell + gap;
    bool colon_on = ((now_ms / 500) % 2) == 0;
    draw_dot_colon(x, y, cell, r, colon_on);                x += cell + gap;
    draw_dot_digit(mm / 10, x, y, cell, r, C_AMBER_BRIGHT); x += 3 * cell + gap;
    draw_dot_digit(mm % 10, x, y, cell, r, C_AMBER_BRIGHT);

    /* 18-dot ambient breathing strip */
    for (int i = 0; i < 18; i++) {
        float wave = sinf(t * 1.8f - (float)i * 0.35f);
        uint16_t c = (wave > 0.35f) ? C_AMBER : C_LED_OFF;
        gfx_fill_circle(18 + i * 12, 194, 3, c);
    }

    /* Bottom status card */
    gfx_fill_round_rect(18, 224, 204, 70, 12, C_PANEL_BG);
    gfx_draw_round_rect(18, 224, 204, 70, 12, snap->ap_mode ? C_CYAN : C_BORDER_DIM);

    if (snap->ap_mode && !snap->transport_is_usb) {
        gfx_draw_text_center(233, "AP: AgentBox-Setup", 1, C_CYAN);
        gfx_draw_text_center(251, "PASS: 12345678", 1, C_CREAM);
        gfx_draw_text_center(269, "http://192.168.4.1", 1, C_AMBER_MID);
        return;
    }

    char line1[32];
    char line2[32];
    if (snap->bridge_ok) {
        if (snap->running_count > 0) {
            snprintf(line1, sizeof(line1), "%u ACTIVE / %u TOTAL",
                     (unsigned)snap->running_count, (unsigned)snap->sessions_count);
            strlcpy(line2, "K1 TO VIEW ACTIVE", sizeof(line2));
        } else if (snap->sessions_count > 0) {
            snprintf(line1, sizeof(line1), "0 ACTIVE / %u READY", (unsigned)snap->sessions_count);
            strlcpy(line2, "WAITING HOOK EVENT", sizeof(line2));
        } else {
            strlcpy(line1, snap->transport_is_usb ? "USB BRIDGE READY" : "BRIDGE CONNECTED", sizeof(line1));
            strlcpy(line2, "WAITING HOOK EVENT", sizeof(line2));
        }
    } else if (!snap->wifi_ok) {
        strlcpy(line1, "CONNECTING WI-FI", sizeof(line1));
        strlcpy(line2, "OR PLUG USB CABLE", sizeof(line2));
    } else {
        strlcpy(line1, "SEARCHING BRIDGE", sizeof(line1));
        snprintf(line2, sizeof(line2), "IP %s", snap->ip_str);
    }

    gfx_draw_text_center(242, line1, 1, snap->running_count > 0 ? C_CYAN : C_CREAM);
    gfx_draw_text_center(264, line2, 1, snap->bridge_ok ? C_AMBER_MID : C_AMBER_DIM);
}

static void draw_active_dashboard(const buddy_snapshot_t *snap, int64_t now_ms, float t)
{
    uint16_t led_col = status_color(snap->status);

    /* Banner box */
    gfx_fill_round_rect(14, 36, 212, 54, 10, C_PANEL_BG);
    gfx_draw_round_rect(14, 36, 212, 54, 10, led_col);
    gfx_draw_round_rect(15, 37, 210, 52, 9, led_col);
    gfx_draw_text_center(52, status_banner(snap->status), 3, led_col);

    /* 14x6 LED dot-matrix animation */
    const int cols = 14;
    const int rows = 6;
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            bool on = false;
            if (snap->status == AGENT_THINKING) {
                float wave = sinf(t * 5.0f - (float)c * 0.55f) * 2.3f + 2.5f;
                on = fabsf((float)r - wave) < 1.2f;
            } else if (snap->status == AGENT_TOOL) {
                int bar_h = (int)((sinf(t * 8.0f + (float)c * 0.8f) * 0.5f + 0.5f) * (float)rows);
                on = (rows - r) <= bar_h;
            } else if (snap->status == AGENT_DONE) {
                on = (c == 4 && r == 3) || (c == 5 && r == 4) || (c == 6 && r == 5) ||
                     (c == 7 && r == 4) || (c == 8 && r == 3) || (c == 9 && r == 2) ||
                     (c == 10 && r == 1);
            } else if (snap->status == AGENT_ERROR) {
                bool blink = ((now_ms / 260) % 2) == 0;
                if (r == 0 || r == 5 || c == 0 || c == 13) on = true;
                else if (blink && (c == 6 || c == 7) && r != 4) on = true;
            }
            gfx_fill_circle(28 + c * 14, 114 + r * 14, 4, on ? led_col : C_LED_OFF);
        }
    }

    /* Workspace & scrolling ticker box */
    gfx_fill_round_rect(14, 204, 212, 66, 10, C_PANEL_BG);
    gfx_draw_round_rect(14, 204, 212, 66, 10, C_BORDER_DIM);

    /* Line 1: Conversation title (independent scroll state & pause-before-scroll) */
    const char *raw_title = snap->title[0] ? snap->title : (snap->workspace[0] ? snap->workspace : "workspace");
    if (strcmp(s_last_title, raw_title) != 0) {
        strlcpy(s_last_title, raw_title, sizeof(s_last_title));
        s_title_scroll_ms = now_ms;
    }
    int64_t title_dt = now_ms - s_title_scroll_ms;
    if (title_dt < 0) title_dt = 0;

    if (snap->title_bmp_w > 0 && snap->title_bmp_h > 0) {
        if (snap->title_bmp_w <= 192) {
            gfx_draw_mono1_clipped(24, 213, 24, 216, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, C_CREAM);
        } else {
            int period = (int)snap->title_bmp_w + 32;
            int offset = (title_dt > 900) ? ((int)((title_dt - 900) / 23) % period) : 0;
            int bx = 24 - offset;
            gfx_draw_mono1_clipped(bx, 213, 24, 216, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, C_CREAM);
            gfx_draw_mono1_clipped(bx + period, 213, 24, 216, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, C_CREAM);
        }
    } else {
        int tw_title = gfx_measure_text(raw_title, 2);
        if (tw_title <= 192) {
            gfx_draw_text_clipped(24, 214, 24, 216, raw_title, 2, C_CREAM);
        } else {
            char loop_buf[112];
            snprintf(loop_buf, sizeof(loop_buf), "%s   ", raw_title);
            int loop_w = gfx_measure_text(loop_buf, 2);
            if (loop_w <= 0) loop_w = 1;
            int offset = (title_dt > 900) ? ((int)((title_dt - 900) / 21) % loop_w) : 0;
            int bx = 24 - offset;
            gfx_draw_text_clipped(bx, 214, 24, 216, loop_buf, 2, C_CREAM);
            gfx_draw_text_clipped(bx + loop_w, 214, 24, 216, loop_buf, 2, C_CREAM);
        }
    }

    /* Line 2: Tool / status line (completely independent, NO trailing spaces when measuring) */
    char tool_line[128];
    if (snap->status == AGENT_DONE) {
        if (snap->summary[0]) snprintf(tool_line, sizeof(tool_line), "DONE %s", snap->summary);
        else strlcpy(tool_line, "TASK DONE", sizeof(tool_line));
    } else if (snap->status == AGENT_ERROR) {
        if (snap->summary[0]) snprintf(tool_line, sizeof(tool_line), "ERR %s", snap->summary);
        else strlcpy(tool_line, "ERROR", sizeof(tool_line));
    } else if (snap->tool[0] && snap->arg[0]) {
        snprintf(tool_line, sizeof(tool_line), "%s %s", snap->tool, snap->arg);
    } else if (snap->tool[0]) {
        strlcpy(tool_line, snap->tool, sizeof(tool_line));
    } else {
        strlcpy(tool_line, snap->summary[0] ? snap->summary : "WORKING", sizeof(tool_line));
    }

    if (strcmp(s_last_tool_line, tool_line) != 0) {
        strlcpy(s_last_tool_line, tool_line, sizeof(s_last_tool_line));
        s_tool_scroll_ms = now_ms;
    }
    int64_t tool_dt = now_ms - s_tool_scroll_ms;
    if (tool_dt < 0) tool_dt = 0;

    int tw = gfx_measure_text_md(tool_line);
    if (tw <= 192) {
        gfx_draw_text_md_clipped(24, 245, 24, 216, tool_line, led_col);
    } else {
        char tool_loop[140];
        snprintf(tool_loop, sizeof(tool_loop), "%s   ", tool_line);
        int loop_w = gfx_measure_text_md(tool_loop);
        if (loop_w <= 0) loop_w = 1;
        int offset = (tool_dt > 900) ? ((int)((tool_dt - 900) / 24) % loop_w) : 0;
        int sx = 24 - offset;
        gfx_draw_text_md_clipped(sx, 245, 24, 216, tool_loop, led_col);
        gfx_draw_text_md_clipped(sx + loop_w, 245, 24, 216, tool_loop, led_col);
    }

    /* Footer: clock, elapsed timer, solid harness badge, active count & session index */
    struct tm tm_info;
    get_local_tm(snap, &tm_info);
    char left[16];
    snprintf(left, sizeof(left), "%02d:%02d", tm_info.tm_hour, tm_info.tm_min);
    gfx_draw_text(14, 290, left, 1, C_AMBER_BRIGHT);

    uint32_t elapsed_s = (snap->elapsed_base_ms +
                          (uint32_t)((now_ms - snap->state_changed_ms) > 0
                                         ? (now_ms - snap->state_changed_ms)
                                         : 0)) / 1000U;
    char mid[16];
    snprintf(mid, sizeof(mid), "+%02u:%02u",
             (unsigned)(elapsed_s / 60U), (unsigned)(elapsed_s % 60U));
    gfx_draw_text(52, 290, mid, 1, C_AMBER_MID);

    if (snap->harness[0] != '\0') {
        char tag[8];
        format_harness_tag(snap->harness, tag, sizeof(tag));
        if (tag[0] != '\0') {
            int tw = gfx_measure_text(tag, 1);
            int pw = tw + 12;
            if (pw < 28) pw = 28;
            int px = 126 - pw / 2;
            uint16_t bcol = harness_badge_color(tag);
            gfx_fill_round_rect(px, 287, pw, 13, 3, bcol);
            gfx_draw_text(px + (pw - tw) / 2, 290, tag, 1, C_BG);
        }
    }

    uint16_t total_sess = snap->sessions_count > 0 ? snap->sessions_count : 1;
    char right[28];
    snprintf(right, sizeof(right), "%u ACT %u/%u",
             (unsigned)snap->running_count,
             (unsigned)(snap->active_idx + 1U),
             (unsigned)total_sess);
    int rw = gfx_measure_text(right, 1);
    gfx_draw_text(226 - rw, 290, right, 1, led_col);
}

static void draw_toast(const buddy_snapshot_t *snap, int64_t now_ms)
{
    if (now_ms >= snap->toast_until_ms || snap->toast_text[0] == '\0') return;
    gfx_fill_round_rect(26, 260, 188, 24, 12, C_PANEL_BG);
    gfx_draw_round_rect(26, 260, 188, 24, 12, C_AMBER_BRIGHT);
    gfx_draw_text_center(268, snap->toast_text, 1, C_CREAM);
}

void ui_style_d_render(const buddy_snapshot_t *snap, int64_t now_ms)
{
    gfx_clear(C_BG);

    /* Subtle LED grid backdrop */
    for (int y = 10; y < LCD_HEIGHT - 4; y += 12) {
        for (int x = 10; x < LCD_WIDTH - 4; x += 12) {
            gfx_fill_rect(x, y, 2, 2, C_GRID_DOT);
        }
    }

    draw_top_bar(snap);

    float t = (float)now_ms / 1000.0f;
    if (snap->status == AGENT_IDLE || (snap->ap_mode && !snap->transport_is_usb)) {
        draw_idle_clock(snap, now_ms, t);
    } else {
        draw_active_dashboard(snap, now_ms, t);
    }

    draw_toast(snap, now_ms);
}
