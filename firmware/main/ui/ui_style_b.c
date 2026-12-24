#include "ui/ui_style_b.h"
#include "ui/ui_gfx.h"
#include "app_config.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* ==================== Style B Palette (Neo-Terminal CRT HUD) ==================== */
#define B_BG          RGB565(0x0A, 0x0F, 0x12)
#define B_SCANLINE    RGB565(0x0E, 0x16, 0x1A)
#define B_BAR_BG      RGB565(0x10, 0x1A, 0x20)
#define B_TRACE_HI    RGB565(0x16, 0x22, 0x2A)
#define B_SPARK_BG    RGB565(0x0E, 0x17, 0x1C)
#define B_BORDER_DIM  RGB565(0x1E, 0x29, 0x3B)
#define B_MUTED       RGB565(0x64, 0x74, 0x8B)
#define B_TEXT        RGB565(0xCB, 0xD5, 0xE1)
#define B_BRIGHT      RGB565(0xF8, 0xFA, 0xFC)
#define B_CYAN        RGB565(0x38, 0xBD, 0xF8)
#define B_GREEN       RGB565(0x22, 0xC5, 0x5E)
#define B_AMBER       RGB565(0xF5, 0x9E, 0x0B)
#define B_VIOLET      RGB565(0xA7, 0x8B, 0xFA)
#define B_RED         RGB565(0xEF, 0x44, 0x44)

#define B_TINT_IDLE   RGB565(0x14, 0x1C, 0x24)
#define B_TINT_THINK  RGB565(0x0C, 0x27, 0x3A)
#define B_TINT_TOOL   RGB565(0x2E, 0x1F, 0x07)
#define B_TINT_DONE   RGB565(0x0B, 0x2B, 0x18)
#define B_TINT_ERR    RGB565(0x30, 0x0F, 0x12)

static char    s_b_last_title[96];
static int64_t s_b_title_ms = 0;
static char    s_b_last_trace[64];
static int64_t s_b_trace_ms = 0;

static void get_local_tm_b(const buddy_snapshot_t *snap, struct tm *out_tm)
{
    time_t shifted = time(NULL) + (time_t)snap->tz_offset_s;
    gmtime_r(&shifted, out_tm);
}

static uint16_t status_accent(agent_status_t st)
{
    switch (st) {
    case AGENT_THINKING: return B_CYAN;
    case AGENT_TOOL:     return B_AMBER;
    case AGENT_DONE:     return B_GREEN;
    case AGENT_ERROR:    return B_RED;
    default:             return B_MUTED;
    }
}

static uint16_t status_tint(agent_status_t st)
{
    switch (st) {
    case AGENT_THINKING: return B_TINT_THINK;
    case AGENT_TOOL:     return B_TINT_TOOL;
    case AGENT_DONE:     return B_TINT_DONE;
    case AGENT_ERROR:    return B_TINT_ERR;
    default:             return B_TINT_IDLE;
    }
}

static const char *status_label(agent_status_t st)
{
    switch (st) {
    case AGENT_THINKING: return "THINKING";
    case AGENT_TOOL:     return "RUNNING";
    case AGENT_DONE:     return "DONE";
    case AGENT_ERROR:    return "ERROR";
    default:             return "IDLE";
    }
}

static void draw_top_bar_b(const buddy_snapshot_t *snap, uint16_t accent)
{
    gfx_fill_rect(0, 0, LCD_WIDTH, 27, B_BAR_BG);
    gfx_fill_rect(0, 27, LCD_WIDTH, 1, accent);

    uint16_t link_col = snap->bridge_ok ? B_GREEN
                      : snap->wifi_ok   ? B_AMBER
                      : snap->ap_mode   ? B_CYAN
                                        : B_RED;

    if (!snap->transport_is_usb) {
        int cx = 14, cy = 19;
        gfx_fill_circle(cx, cy, 1, link_col);
        for (int a = -45; a <= 45; a += 15) {
            float rad = (float)a * 3.14159f / 180.0f;
            gfx_fill_rect(cx + (int)(sinf(rad) * 4.5f), cy - (int)(cosf(rad) * 4.5f), 2, 2, link_col);
            gfx_fill_rect(cx + (int)(sinf(rad) * 8.0f), cy - (int)(cosf(rad) * 8.0f), 2, 2, link_col);
        }
    } else {
        gfx_fill_rect(10, 11, 10, 8, link_col);
        gfx_fill_rect(13, 9, 4, 2, link_col);
    }

    if (snap->muted) {
        gfx_draw_circle_ring(30, 14, 4, B_RED);
        gfx_draw_line(27, 17, 33, 11, B_RED);
    }

    /* Session tabs [1] [2] [3] */
    int total_tabs = snap->sessions_count > 0 ? snap->sessions_count : 1;
    if (total_tabs > 4) total_tabs = 4;
    for (int i = 0; i < total_tabs; i++) {
        int tx = 50 + i * 28;
        char tab[8];
        snprintf(tab, sizeof(tab), "[%d]", i + 1);
        if (i == (int)snap->active_idx) {
            gfx_fill_rect(tx - 2, 6, 22, 15, accent);
            gfx_draw_text(tx, 10, tab, 1, B_BG);
        } else {
            gfx_draw_text(tx, 10, tab, 1, B_MUTED);
        }
    }

    struct tm tm_info;
    get_local_tm_b(snap, &tm_info);
    char clk[12];
    snprintf(clk, sizeof(clk), "%02d:%02d", tm_info.tm_hour, tm_info.tm_min);
    int cw = gfx_measure_text(clk, 1);
    gfx_draw_text(230 - cw, 10, clk, 1, B_TEXT);
}

static void draw_banner_b(const buddy_snapshot_t *snap, int64_t now_ms, uint16_t accent)
{
    gfx_fill_rect(10, 34, 220, 70, status_tint(snap->status));
    gfx_draw_rect(10, 34, 220, 70, 1, accent);

    static const char *SPIN[4] = { "|", "/", "-", "\\" };
    const char *sym = (snap->status == AGENT_THINKING || snap->status == AGENT_TOOL)
                    ? SPIN[(now_ms / 130) % 4]
                    : (snap->status == AGENT_DONE)  ? "+"
                    : (snap->status == AGENT_ERROR) ? "!"
                                                    : "*";

    char head[24];
    snprintf(head, sizeof(head), "%s %s", sym, status_label(snap->status));
    gfx_draw_text_clipped(18, 42, 16, 174, head, 2, accent);

    /* Right side elapsed + tool count */
    uint32_t elapsed_s = 0;
    if (snap->status != AGENT_IDLE) {
        int64_t dt = now_ms - snap->state_changed_ms;
        if (dt < 0) dt = 0;
        elapsed_s = (snap->elapsed_base_ms + (uint32_t)dt) / 1000U;
    }
    char right_top[16];
    snprintf(right_top, sizeof(right_top), "%02u:%02u",
             (unsigned)(elapsed_s / 60U), (unsigned)(elapsed_s % 60U));
    int rw = gfx_measure_text(right_top, 1);
    gfx_draw_text(222 - rw, 42, right_top, 1, B_TEXT);

    char tcnt[16];
    snprintf(tcnt, sizeof(tcnt), "T:%u", (unsigned)snap->tools_count);
    int tcw = gfx_measure_text(tcnt, 1);
    gfx_draw_text(222 - tcw, 52, tcnt, 1, B_MUTED);

    /* Row 2: Conversation title (CJK bitmap or 7x12 Menlo, independent scroll) */
    const char *raw_title = snap->title[0] ? snap->title : (snap->workspace[0] ? snap->workspace : "standby");
    if (strcmp(s_b_last_title, raw_title) != 0) {
        strlcpy(s_b_last_title, raw_title, sizeof(s_b_last_title));
        s_b_title_ms = now_ms;
    }
    int64_t title_dt = now_ms - s_b_title_ms;
    if (title_dt < 0) title_dt = 0;

    if (snap->title_bmp_w > 0 && snap->title_bmp_h > 0) {
        if (snap->title_bmp_w <= 204) {
            gfx_draw_mono1_clipped(18, 64, 18, 222, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, B_BRIGHT);
        } else {
            int period = (int)snap->title_bmp_w + 32;
            int offset = (title_dt > 900) ? ((int)((title_dt - 900) / 23) % period) : 0;
            int bx = 18 - offset;
            gfx_draw_mono1_clipped(bx, 64, 18, 222, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, B_BRIGHT);
            gfx_draw_mono1_clipped(bx + period, 64, 18, 222, snap->title_bmp,
                                   snap->title_bmp_w, snap->title_bmp_h, B_BRIGHT);
        }
    } else {
        int tw = gfx_measure_text_md(raw_title);
        if (tw <= 204) {
            gfx_draw_text_md_clipped(18, 66, 18, 222, raw_title, B_BRIGHT);
        } else {
            char loop_buf[112];
            snprintf(loop_buf, sizeof(loop_buf), "%s   ", raw_title);
            int loop_w = gfx_measure_text_md(loop_buf);
            if (loop_w <= 0) loop_w = 1;
            int offset = (title_dt > 900) ? ((int)((title_dt - 900) / 23) % loop_w) : 0;
            int bx = 18 - offset;
            gfx_draw_text_md_clipped(bx, 66, 18, 222, loop_buf, B_BRIGHT);
            gfx_draw_text_md_clipped(bx + loop_w, 66, 18, 222, loop_buf, B_BRIGHT);
        }
    }

    /* Row 3: model & workspace */
    char mline[32];
    snprintf(mline, sizeof(mline), "M:%s", snap->model[0] ? snap->model : "auto");
    gfx_draw_text_clipped(18, 88, 18, 134, mline, 1, B_MUTED);

    char wline[36];
    snprintf(wline, sizeof(wline), "W:%s", snap->workspace[0] ? snap->workspace : "-");
    int ww = gfx_measure_text(wline, 1);
    int wx = 222 - ww;
    if (wx < 138) wx = 138;
    gfx_draw_text_clipped(wx, 88, 138, 222, wline, 1, B_MUTED);
}

static void draw_trace_b(const buddy_snapshot_t *snap, int64_t now_ms, uint16_t accent)
{
    gfx_draw_text(12, 113, ">> LIVE TRACE", 1, B_CYAN);

    const char *b_stat = (snap->bridge_ok && snap->transport_is_usb) ? "USB:OK"
                       : snap->bridge_ok                             ? "HOOK:OK"
                       : snap->ap_mode                               ? "AP MODE"
                       : !snap->wifi_ok                              ? "NO WIFI"
                                                                     : "SEARCH..";
    uint16_t b_col = snap->bridge_ok ? B_GREEN : B_AMBER;
    int bw = gfx_measure_text(b_stat, 1);
    gfx_draw_text(228 - bw, 113, b_stat, 1, b_col);

    gfx_fill_rect(10, 124, 220, 1, B_BORDER_DIM);

    if (snap->ap_mode && !snap->transport_is_usb) {
        gfx_draw_text_md_clipped(14, 134, 14, 226, "AP: AgentBox-Setup", B_CYAN);
        gfx_draw_text_md_clipped(14, 156, 14, 226, "PASS: 12345678", B_BRIGHT);
        gfx_draw_text_md_clipped(14, 178, 14, 226, "http://192.168.4.1", B_AMBER);
        return;
    }

    if (snap->trace_count == 0) {
        gfx_draw_text_md_clipped(14, 146, 14, 226, "-- awaiting hook", B_MUTED);
        return;
    }

    for (int i = 0; i < (int)snap->trace_count; i++) {
        int ry = 130 + i * 20;
        bool is_last = (i == (int)snap->trace_count - 1);
        const char *line = snap->trace[i];

        if (is_last) {
            gfx_fill_rect(10, ry - 2, 220, 16, B_TRACE_HI);
            if (strcmp(s_b_last_trace, line) != 0) {
                strlcpy(s_b_last_trace, line, sizeof(s_b_last_trace));
                s_b_trace_ms = now_ms;
            }
            int64_t dt = now_ms - s_b_trace_ms;
            if (dt < 0) dt = 0;

            bool cursor_on = ((now_ms / 450) % 2) == 0;
            char decorated[72];
            snprintf(decorated, sizeof(decorated), "%s%s", line, cursor_on ? "_" : "");

            int tw = gfx_measure_text_md(line);
            if (tw + 8 <= 212) {
                gfx_draw_text_md_clipped(14, ry, 14, 226, decorated, accent);
            } else {
                char loop_buf[80];
                snprintf(loop_buf, sizeof(loop_buf), "%s   ", line);
                int loop_w = gfx_measure_text_md(loop_buf);
                if (loop_w <= 0) loop_w = 1;
                int offset = (dt > 900) ? ((int)((dt - 900) / 24) % loop_w) : 0;
                int sx = 14 - offset;
                gfx_draw_text_md_clipped(sx, ry, 14, 226, loop_buf, accent);
                gfx_draw_text_md_clipped(sx + loop_w, ry, 14, 226, loop_buf, accent);
            }
        } else {
            gfx_draw_text_md_clipped(14, ry, 14, 226, line, B_TEXT);
        }
    }
}

static void draw_sparkline_b(const buddy_snapshot_t *snap, float t, uint16_t accent)
{
    gfx_fill_rect(10, 218, 220, 62, B_SPARK_BG);
    gfx_draw_rect(10, 218, 220, 62, 1, B_BORDER_DIM);

    const int bars = 26;
    for (int b = 0; b < bars; b++) {
        float h = 4.0f;
        switch (snap->status) {
        case AGENT_IDLE:
            h = 4.0f + (float)((b * 7) % 6);
            break;
        case AGENT_THINKING:
            h = 10.0f + fabsf(sinf(t * 4.0f + (float)b * 0.45f)) * 36.0f;
            break;
        case AGENT_TOOL:
            h = 12.0f + fabsf(sinf(t * 9.0f + (float)b * 0.7f)) * 40.0f;
            break;
        case AGENT_DONE:
            h = 30.0f - fabsf((float)b - 12.5f) * 1.4f + sinf(t * 3.0f + (float)b) * 4.0f;
            break;
        case AGENT_ERROR:
            h = ((b % 2) == 0 ? 44.0f : 12.0f) * (sinf(t * 7.0f) > 0.0f ? 1.0f : 0.55f);
            break;
        }
        int ih = (int)h;
        if (ih < 3) ih = 3;
        if (ih > 52) ih = 52;
        uint16_t col = (b == bars - 1) ? B_BRIGHT : accent;
        gfx_fill_rect(16 + b * 8, 274 - ih, 5, ih, col);
    }
}

static void format_harness_tag_b(const char *harness, char *out, size_t max_len)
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

static uint16_t harness_badge_color_b(const char *tag)
{
    if (strcmp(tag, "AGY") == 0) return B_AMBER;
    if (strcmp(tag, "DSH") == 0) return B_CYAN;
    if (strcmp(tag, "CLD") == 0) return B_VIOLET;
    if (strcmp(tag, "CDX") == 0) return B_GREEN;
    return B_BRIGHT;
}

static void draw_footer_b(const buddy_snapshot_t *snap, uint16_t accent)
{
    gfx_fill_rect(0, 294, LCD_WIDTH, 26, B_BAR_BG);
    gfx_fill_rect(0, 294, LCD_WIDTH, 1, B_BORDER_DIM);

    const char *keys = snap->muted ? "K1:SESS HOLD:UI K2:ON" : "K1:SESS HOLD:UI K2:MT";
    gfx_draw_text(10, 303, keys, 1, B_MUTED);

    const char *link = snap->transport_is_usb ? "USB" : "WIFI";
    int lw = gfx_measure_text(link, 1);
    gfx_draw_text(230 - lw, 303, link, 1, accent);

    if (snap->harness[0] != '\0' && snap->status != AGENT_IDLE) {
        char tag[8];
        format_harness_tag_b(snap->harness, tag, sizeof(tag));
        if (tag[0] != '\0') {
            int tw = gfx_measure_text(tag, 1);
            int pw = tw + 10;
            if (pw < 26) pw = 26;
            int bx = (230 - lw) - 6 - pw;
            uint16_t bcol = harness_badge_color_b(tag);
            gfx_fill_round_rect(bx, 300, pw, 13, 3, bcol);
            gfx_draw_text(bx + (pw - tw) / 2, 303, tag, 1, B_BG);
        }
    }
}

static void draw_toast_b(const buddy_snapshot_t *snap, int64_t now_ms, uint16_t accent)
{
    if (now_ms >= snap->toast_until_ms || snap->toast_text[0] == '\0') return;
    gfx_fill_round_rect(26, 256, 188, 24, 12, B_BAR_BG);
    gfx_draw_round_rect(26, 256, 188, 24, 12, accent);
    gfx_draw_text_center(264, snap->toast_text, 1, B_BRIGHT);
}

void ui_style_b_render(const buddy_snapshot_t *snap, int64_t now_ms)
{
    gfx_clear(B_BG);

    /* Subtle CRT scanlines */
    for (int y = 2; y < LCD_HEIGHT; y += 4) {
        gfx_fill_rect(0, y, LCD_WIDTH, 1, B_SCANLINE);
    }

    uint16_t accent = status_accent(snap->status);
    float t = (float)now_ms / 1000.0f;

    draw_top_bar_b(snap, accent);
    draw_banner_b(snap, now_ms, accent);
    draw_trace_b(snap, now_ms, accent);
    draw_sparkline_b(snap, t, accent);
    draw_footer_b(snap, accent);
    draw_toast_b(snap, now_ms, accent);
}
