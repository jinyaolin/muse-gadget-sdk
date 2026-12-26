/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Muse's face in text mode: the muse_ui.h API for boards with CONFIG_MUSE_UI_TEXT, in place of muse_ui.c. What the
 * LVGL face says, as an early virtual pet's screen would: a status line, the state's name, a 16 x 16 pet, a level
 * meter, five lines of caption and a hint for the buttons. The text is the 16 px fonts' half as large again.
 *
 * - Nothing is kept of the screen but a hash per line: a line is drawn again, whole, when what it shows changes. Each
 *   goes to the panel a BAND_ROWS strip at a time from the one strip buffer, and waits for its transfer.
 * - Link's setup prompt and a pairing code take the caption's lines. The prompt arms once its lines are on the panel.
 * - Asleep, the backlight is off and the panel sleeps; nothing is drawn until it wakes, then everything is.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_console.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_mem.h"
#include "muse_menu.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_tui.h"
#include "muse_tui_priv.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_tui";

#define BAND_ROWS 4                 /* the strip: TUI_W x BAND_ROWS pixels, 1920 bytes */
#define TICK_MS 100
#define PET_FRAME_MS 500
#define UI_STACK 4096
#define MARGIN 8

/* The layout, top down. */
#define Y_STATUS 4
#define Y_MODE 32
#define Y_PET 60
#define PET_SCALE 5
#define PET_PX (16 * PET_SCALE)
#define Y_METER 148
#define METER_H 8
#define Y_CAPTION 162
#define CAPTION_LINES 5
#define Y_HINT 292

static esp_lcd_panel_handle_t s_panel;
static uint16_t *s_band;
static SemaphoreHandle_t s_sent;
static TaskHandle_t s_task;
static atomic_bool s_paused, s_dark;
static atomic_int s_preview_brightness = -1, s_volume_hint;
static int s_brightness = -1;

/* ─── The panel ─────────────────────────────────────────────────────────── */

static bool on_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *data, void *ctx)
{
    (void)io;
    (void)data;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_sent, &woken);
    return woken == pdTRUE;
}

/* The strip's first rows rows to the panel at y, and wait until they're there (the strip is then free again). */
static void band_send(int y, int rows)
{
    xSemaphoreTake(s_sent, 0);
    if (esp_lcd_panel_draw_bitmap(s_panel, 0, y, TUI_W, y + rows, s_band) == ESP_OK) {
        xSemaphoreTake(s_sent, pdMS_TO_TICKS(200));
    }
}

static void band_fill(uint16_t color)
{
    for (int i = 0; i < TUI_W * BAND_ROWS; i++) {
        s_band[i] = color;
    }
}

void muse_tui_fill(int y0, int y1, uint16_t color)
{
    band_fill(color);
    for (int y = y0; y < y1; y += BAND_ROWS) {
        band_send(y, y1 - y < BAND_ROWS ? y1 - y : BAND_ROWS);
    }
}

/* Ink over paper in fifths: lut[n] is a pixel n quarters covered (both as the panel takes them). */
static void ink_lut(uint16_t fg, uint16_t bg, uint16_t lut[5])
{
    static const uint16_t WEIGHT[5] = { 0, 96, 160, 216, 256 };   /* of 256: a half-covered edge still reads */
    uint16_t f = __builtin_bswap16(fg), b = __builtin_bswap16(bg);
    int fr = f >> 11, fg6 = (f >> 5) & 0x3F, fb = f & 0x1F, br = b >> 11, bg6 = (b >> 5) & 0x3F, bb = b & 0x1F;
    for (int n = 0; n < 5; n++) {
        int w = WEIGHT[n];
        int r = br + (fr - br) * w / 256, g = bg6 + (fg6 - bg6) * w / 256, bl = bb + (fb - bb) * w / 256;
        lut[n] = __builtin_bswap16((uint16_t)(r << 11 | g << 5 | bl));
    }
}

static inline int glyph_bit(const muse_tui_glyph_t *g, int sx, int sy)
{
    if (sx >= g->w || sy >= g->h) {
        return 0;
    }
    uint32_t bit = (uint32_t)sy * g->w + sx;
    return (g->bits[bit >> 3] >> (7 - (bit & 7))) & 1;
}

/* The glyph's rows that fall in the strip, whose first row is the line's row line_y. A screen pixel is two halves
 * each way; each half is the font's pixel it falls in, so at a scale and a half every third pixel is a mean. The
 * halves are counted from the pen and the line's top, not from the glyph's own box, so every glyph of a line is
 * sampled on the one grid: boxes that start on odd and even pixels still sit on the same baseline. */
static void blit(const muse_tui_glyph_t *g, int pen, int line_y, const uint16_t lut[5])
{
    const int S = TUI_SCALE2;
    /* The box in the font's pixels from the pen: columns [g->x, g->x + w), rows [g->y, g->y + h * yscale). */
    const int fx0 = g->x, fx1 = g->x + g->w, fy0 = g->y, fy1 = g->y + g->h * g->yscale;
    const int dx0 = fx0 * S / 2, dx1 = (fx1 * S + 1) / 2;   /* the screen columns it can touch */
    for (int r = 0; r < BAND_ROWS; r++) {
        int dy = line_y + r;
        int ya = 2 * dy / S, yb = (2 * dy + 1) / S;   /* the font rows of this screen row's two halves */
        if (yb < fy0 || ya >= fy1) {
            continue;
        }
        int sya = ya >= fy0 && ya < fy1 ? (ya - fy0) / g->yscale : -1;
        int syb = yb >= fy0 && yb < fy1 ? (yb - fy0) / g->yscale : -1;
        uint16_t *dst = s_band + r * TUI_W;
        for (int dx = dx0; dx < dx1; dx++) {
            int x = pen + dx;
            if ((unsigned)x >= TUI_W || dx < 0) {
                continue;
            }
            int sxa = 2 * dx / S - fx0, sxb = (2 * dx + 1) / S - fx0;
            int n = 0;
            if (sya >= 0) {
                n += (sxa >= 0 ? glyph_bit(g, sxa, sya) : 0) + (sxb >= 0 ? glyph_bit(g, sxb, sya) : 0);
            }
            if (syb >= 0) {
                n += (sxa >= 0 ? glyph_bit(g, sxa, syb) : 0) + (sxb >= 0 ? glyph_bit(g, sxb, syb) : 0);
            }
            if (n) {
                dst[x] = lut[n];
            }
        }
    }
}

/* A character no font has: a hollow box. */
static void blit_box(int pen, int w, int line_y, uint16_t fg)
{
    const int top = TUI_PX(2), bottom = TUI_PX(14) - 1;
    for (int r = 0; r < BAND_ROWS; r++) {
        int y = line_y + r;
        if (y < top || y > bottom) {
            continue;
        }
        uint16_t *dst = s_band + r * TUI_W;
        for (int x = pen + 1; x < pen + w - 1 && x < TUI_W; x++) {
            if (x >= 0 && (y == top || y == bottom || x == pen + 1 || x == pen + w - 2)) {
                dst[x] = fg;
            }
        }
    }
}

static void blit_text(int x, const char *text, const uint16_t lut[5], bool wide, int line_y)
{
    for (uint32_t cp; (cp = muse_tui_utf8_next(&text)) && cp != '\n' && x < TUI_W;) {
        muse_tui_glyph_t g;
        if (muse_tui_glyph(cp, wide, &g)) {
            blit(&g, x, line_y, lut);
            x += TUI_PX(g.adv);
        } else {
            int w = muse_tui_cp_width(cp, wide);
            blit_box(x, w, line_y, lut[4]);
            x += w;
        }
    }
}

static void line_draw(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg,
                      bool wide)
{
    if (x < 0) {
        x = (TUI_W - muse_tui_text_width(text, wide)) / 2;
    }
    int rx = right ? TUI_W - 2 * MARGIN - muse_tui_text_width(right, false) : 0;
    uint16_t lut[5], right_lut[5];
    ink_lut(fg, bg, lut);
    ink_lut(right_fg, bg, right_lut);
    for (int ly = 0; ly < TUI_CELL; ly += BAND_ROWS) {
        band_fill(bg);
        blit_text(x, text, lut, wide, ly);
        if (right) {
            blit_text(rx, right, right_lut, false, ly);
        }
        band_send(y + ly, BAND_ROWS);
    }
}

void muse_tui_line(int y, int x, const char *text, uint16_t fg, uint16_t bg, bool wide)
{
    line_draw(y, x, text, fg, NULL, 0, bg, wide);
}

void muse_tui_line2(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg)
{
    line_draw(y, x, text, fg, right, right_fg, bg, false);
}

/* ─── The face's lines, each drawn only when it changes ─────────────────── */

enum { L_STATUS, L_MODE, L_PET, L_METER, L_CAPTION, L_HINT = L_CAPTION + CAPTION_LINES, L_COUNT };
static uint32_t s_shown[L_COUNT];   /* what each shows, hashed; 0: nothing known (draw it) */

static uint32_t hash(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

static void face_invalidate(void)
{
    memset(s_shown, 0, sizeof(s_shown));
}

/* Line slot at y shows text: drawn if it didn't. */
static void line_show(int slot, int y, int x, const char *text, uint16_t fg, bool wide)
{
    uint32_t h = hash(2166136261u, text, strlen(text));
    h = hash(h, &fg, sizeof(fg));
    h = hash(h, &x, sizeof(x));
    h = hash(h, &wide, sizeof(wide)) | 1;
    if (h != s_shown[slot]) {
        muse_tui_line(y, x, text, fg, TUI_BLACK, wide);
        s_shown[slot] = h;
    }
}

/* ─── The pet ───────────────────────────────────────────────────────────── */

enum {
    PET_IDLE, PET_BLINK, PET_LISTEN_A, PET_LISTEN_B, PET_THINK_A, PET_THINK_B, PET_SPEAK_A, PET_SPEAK_B, PET_ERROR,
    PET_BYE, PET_HAPPY, PET_EGG, PET_COUNT,
};

/* 16 rows of 16 pixels each, the MSB the left one (tools/muse/tui_pet.py draws them from ASCII art). */
static const uint16_t PET[PET_COUNT][16] = {
    [PET_IDLE] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_BLINK] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_LISTEN_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8181, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_LISTEN_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_THINK_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8c0d, 0x8c0d, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_THINK_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0xb031, 0xb031, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_SPEAK_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_SPEAK_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_ERROR] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9429, 0x8811, 0x9429, 0x8001, 0x8181, 0x8241, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_BYE] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_HAPPY] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8811, 0x9429, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [PET_EGG] = { 0x0000, 0x03c0, 0x0420, 0x0810, 0x1008, 0x1008, 0x2004, 0x2804, 0x34a4, 0x2354, 0x200c, 0x2004, 0x1008, 0x0810, 0x07e0, 0x0000 },
};

static int pet_frame(muse_mode_t mode, muse_voice_view_t view, int64_t now_us)
{
    int beat = (int)(now_us / (PET_FRAME_MS * 1000));
    if (view == MUSE_VOICE_VIEW_CONNECTING) {
        return PET_EGG;
    }
    if (view == MUSE_VOICE_VIEW_LISTENING) {
        mode = MUSE_MODE_LISTENING;
    } else if (view == MUSE_VOICE_VIEW_THINKING || view == MUSE_VOICE_VIEW_WORKING) {
        mode = MUSE_MODE_THINKING;
    } else if (view == MUSE_VOICE_VIEW_SPEAKING) {
        mode = MUSE_MODE_SPEAKING;
    } else if (view == MUSE_VOICE_VIEW_READY) {
        mode = MUSE_MODE_IDLE;
    }
    switch (mode) {
    case MUSE_MODE_BOOT: return PET_EGG;
    case MUSE_MODE_LISTENING: return beat & 1 ? PET_LISTEN_B : PET_LISTEN_A;
    case MUSE_MODE_THINKING: return beat & 2 ? PET_THINK_B : PET_THINK_A;
    case MUSE_MODE_SPEAKING: return beat & 1 ? PET_SPEAK_B : PET_SPEAK_A;
    case MUSE_MODE_ERROR: return PET_ERROR;
    case MUSE_MODE_OFF: return PET_BYE;
    default:
        if (muse_state_happiness() > 0.05f) {
            return PET_HAPPY;
        }
        return beat % 8 == 7 ? PET_BLINK : PET_IDLE;
    }
}

static void pet_show(int frame, int bob, uint16_t color)
{
    uint32_t h = ((uint32_t)frame << 20 | (uint32_t)bob << 16 | color) + 1;
    if (h == s_shown[L_PET]) {
        return;
    }
    s_shown[L_PET] = h;
    const int x0 = (TUI_W - PET_PX) / 2;
    for (int y = 0; y < PET_PX + PET_SCALE; y += BAND_ROWS) {   /* a cell more than the pet: where it bobs */
        band_fill(TUI_BLACK);
        for (int r = 0; r < BAND_ROWS; r++) {
            int py = y + r - bob;
            if (py < 0 || py >= PET_PX) {
                continue;
            }
            uint16_t bits = PET[frame][py / PET_SCALE];
            uint16_t *dst = s_band + r * TUI_W + x0;
            for (int c = 0; c < 16; c++) {
                if (bits & (0x8000 >> c)) {
                    for (int i = 0; i < PET_SCALE; i++) {
                        dst[c * PET_SCALE + i] = color;
                    }
                }
            }
        }
        band_send(Y_PET + y, BAND_ROWS);
    }
}

#define METER_SEGS 14
static void meter_show(int lit, uint16_t color)
{
    uint32_t h = ((uint32_t)(lit + 1) << 16 | color) + 1;
    if (h == s_shown[L_METER]) {
        return;
    }
    s_shown[L_METER] = h;
    const int seg = 10, gap = 4, span = METER_SEGS * (seg + gap) - gap, x0 = (TUI_W - span) / 2;
    for (int y = 0; y < METER_H; y += BAND_ROWS) {
        band_fill(TUI_BLACK);
        if (lit >= 0) {
            for (int i = 0; i < METER_SEGS; i++) {
                int rank = (2 * i - (METER_SEGS - 1)) / 2;
                bool on = (rank < 0 ? -rank : rank) < (lit + 1) / 2;
                for (int r = 0; r < BAND_ROWS; r++) {
                    for (int x = 0; x < seg; x++) {
                        s_band[r * TUI_W + x0 + i * (seg + gap) + x] = on ? color : TUI_SELECTED;
                    }
                }
            }
        }
        band_send(Y_METER + y, BAND_ROWS);
    }
}

/* ─── The caption ───────────────────────────────────────────────────────── */

/* The next line of text that fits w pixels, into out: broken at a space if it can be, else between characters (as
 * CJK breaks). Returns where the following line starts. */
static const char *wrap_line(const char *text, int w, char *out, size_t cap)
{
    const char *start = text, *p = text, *brk = NULL, *end, *next;
    int used = 0;
    for (;;) {
        const char *at = p;
        uint32_t cp = muse_tui_utf8_next(&p);
        if (!cp) {
            end = next = at;
            break;
        }
        if (cp == '\n') {
            end = at;
            next = p;
            break;
        }
        int cw = muse_tui_cp_width(cp, false);
        if (used + cw > w || (size_t)(p - start) >= cap) {
            if (cp == ' ') {
                end = at;
                next = p;
            } else if (brk) {
                end = brk;
                next = brk + 1;
            } else {
                end = next = at;
            }
            break;
        }
        if (cp == ' ') {
            brk = at;
        }
        used += cw;
    }
    size_t n = (size_t)(end - start);
    memcpy(out, start, n);
    out[n] = '\0';
    return next > start ? next : start + 1;   /* always onwards */
}

static void caption_show(const char *caption)
{
    const int w = TUI_W - 2 * MARGIN;
    char line[64];
    int n = 0;
    for (const char *p = caption; *p && n <= 2; n++) {
        p = wrap_line(p, w, line, sizeof(line));
    }
    bool center = n <= 2;   /* a status or a hint; a reply reads from the left */
    const char *p = caption;
    for (int i = 0; i < CAPTION_LINES; i++) {
        line[0] = '\0';
        if (*p) {
            p = wrap_line(p, w, line, sizeof(line));
        }
        line_show(L_CAPTION + i, Y_CAPTION + i * TUI_CELL, center ? TUI_CENTER : MARGIN, line, TUI_TEXT, false);
    }
}

/* Link's setup prompt or a phone's pairing code, on the caption's lines. */
static void card_show(const char *title, const char *code, const char *hint)
{
    const char *const text[CAPTION_LINES] = { title, "", code, "", hint };
    for (int i = 0; i < CAPTION_LINES; i++) {
        line_show(L_CAPTION + i, Y_CAPTION + i * TUI_CELL, TUI_CENTER, text[i], i == 0 ? TUI_ACCENT : i == 2 ? TUI_TEXT : TUI_DIM,
                  i == 2);
    }
}

/* ─── The face ──────────────────────────────────────────────────────────── */

static const char *idle_name(muse_wifi_state_t wifi)
{
    static bool joined;   /* since boot: from then on, a drop is reconnecting */
    switch (wifi) {
    case MUSE_WIFI_CONNECTED:
        joined = true;
        return TUI_T("READY", "準備好了");
    case MUSE_WIFI_OFF: return TUI_T("WI-FI OFF", "Wi-Fi 已關閉");
    case MUSE_WIFI_NO_NETWORK: return TUI_T("SET UP WI-FI", "請設定 Wi-Fi");
    case MUSE_WIFI_NOT_NEARBY: return TUI_T("NO WI-FI", "找不到 Wi-Fi");
    default: return joined ? TUI_T("RECONNECTING", "重新連線中") : TUI_T("CONNECTING", "連線中");
    }
}

static const char *mode_name(muse_mode_t mode)
{
    switch (mode) {
    case MUSE_MODE_BOOT: return TUI_T("WAKING UP", "啟動中");
    case MUSE_MODE_LISTENING: return TUI_T("LISTENING", "聆聽中");
    case MUSE_MODE_THINKING: return TUI_T("THINKING", "思考中");
    case MUSE_MODE_SPEAKING: return TUI_T("SPEAKING", "說話中");
    case MUSE_MODE_ERROR: return TUI_T("ERROR", "發生錯誤");
    case MUSE_MODE_OFF: return TUI_T("GOODBYE", "再見");
    default: return "";
    }
}

static uint16_t mode_color(muse_mode_t mode)
{
    switch (mode) {
    case MUSE_MODE_LISTENING: return TUI_GREEN;
    case MUSE_MODE_THINKING: return TUI_YELLOW;
    case MUSE_MODE_SPEAKING: return TUI_BLUE;
    case MUSE_MODE_ERROR: return TUI_DANGER;
    case MUSE_MODE_BOOT:
    case MUSE_MODE_OFF: return TUI_DIM;
    default: return TUI_ACCENT;
    }
}

static bool s_card;             /* the caption's lines show the pairing card */
static bool s_prompt_up;        /* and it is Link's setup prompt, on the panel */
static int64_t s_volume_until_us;
static int s_volume_shown;

static void prompt_gone(void)
{
    if (s_prompt_up) {
        s_prompt_up = false;
        muse_link_prompt_hidden();
    }
}

static void face_tick(int64_t now_us)
{
    /* The UI task's only: off its stack. */
    static muse_wifi_status_t w;
    static muse_ble_status_t b;
    static muse_chat_status_t h;
    static char caption[MUSE_CAPTION_MAX];
    static uint32_t caption_version, presence_version;
    static char presence_text[MUSE_PRESENCE_TEXT_MAX];
    static muse_presence_t presence;
    char buf[64];

    muse_mode_t mode = muse_state_mode(NULL);
    bool call = muse_voice_in_call();
    muse_voice_view_t view = call ? muse_voice_call_view() : MUSE_VOICE_VIEW_NONE;
    muse_wifi_status(&w);
    muse_ble_status(&b);
    muse_chat_status(&h);
    muse_power_t p = muse_state_power();
    bool paired = h.state != MUSE_CHAT_NOT_SET;

    /* The status line: the radios and the battery, or a volume that was just set. */
    int vol = atomic_exchange(&s_volume_hint, 0);
    if (vol) {
        s_volume_shown = vol - 1;
        s_volume_until_us = now_us + 1500000;
    }
    if (now_us < s_volume_until_us) {
        snprintf(buf, sizeof(buf), TUI_T("VOLUME %d%%", "音量 %d%%"), s_volume_shown);
        line_show(L_STATUS, Y_STATUS, TUI_CENTER, buf, TUI_TEXT, false);
    } else {
        char batt[16] = "";
        if (p.battery_pct >= 0) {
            snprintf(batt, sizeof(batt), "%d%%%s", p.battery_pct, p.charging ? "+" : "");
        } else if (p.usb) {
            strlcpy(batt, "USB", sizeof(batt));
        }
        const char *wifi = w.state == MUSE_WIFI_CONNECTED ? "WiFi  "
                         : w.state == MUSE_WIFI_CONNECTING || w.state == MUSE_WIFI_FAILED ? "wifi..  " : "";
        const char *ble = b.state == MUSE_BLE_CONNECTED ? "BT*  " : b.state != MUSE_BLE_OFF ? "BT  " : "";
        snprintf(buf, sizeof(buf), "%s%s%s", wifi, ble, batt);
        line_show(L_STATUS, Y_STATUS, TUI_CENTER, buf, TUI_DIM, false);
    }

    /* The state's name; idle, what Muse itself is doing if it says. */
    muse_state_presence(&presence, presence_text, sizeof(presence_text), &presence_version);
    const char *label = call ? muse_voice_call_label() : NULL;
    const char *name = label && label[0] ? label
                     : mode != MUSE_MODE_IDLE ? mode_name(mode)
                     : (presence == MUSE_PRESENCE_BUSY || presence == MUSE_PRESENCE_APPROVAL) && presence_text[0] ? presence_text
                     : call ? "" : idle_name(w.state);
    uint16_t color = mode_color(mode);
    bool wide = muse_tui_text_width(name, true) <= TUI_W - 2 * MARGIN;
    line_show(L_MODE, Y_MODE, TUI_CENTER, name, color, wide);

    /* The pet. It bobs while idle, out of a call (a call's CPU and SPI are the call's). */
    int frame = pet_frame(mode, view, now_us);
    int bob = !call && mode == MUSE_MODE_IDLE && (now_us / (PET_FRAME_MS * 2000)) % 2 ? 2 : 0;
    pet_show(frame, bob, color);

    int lit = -1;
    if (mode == MUSE_MODE_LISTENING || view == MUSE_VOICE_VIEW_LISTENING) {
        float level = muse_state_level();
        lit = (int)(level * METER_SEGS + 0.5f);
        lit = lit < 0 ? 0 : lit > METER_SEGS ? METER_SEGS : lit;
    }
    meter_show(lit, TUI_GREEN);

    /* Link's setup prompt, a phone's pairing code, or the caption. */
    bool confirm = !b.passkey && muse_link_state() == MUSE_LINK_CONFIRM;
    s_card = confirm || b.passkey;
    if (confirm) {
        card_show(TUI_T("Pair with Muse app", "與 Muse App 配對"), TUI_T("Press OK", "請按 OK"),
                  TUI_T("to confirm pairing", "確認配對"));
        s_prompt_up = true;
        muse_link_prompt_shown();   /* its lines are on the panel (each line waits for its transfer): it arms */
    } else {
        prompt_gone();
        if (b.passkey) {
            snprintf(buf, sizeof(buf), "%06lu", (unsigned long)b.passkey);
            card_show(TUI_T("Pairing code", "配對碼"), buf, TUI_T("Enter it on your phone", "請在手機上輸入"));
        } else {
            muse_state_caption(caption, sizeof(caption), &caption_version);
            if (caption[0]) {
                muse_state_caption_shown();   /* on show: a pending hint's stay runs */
            }
            caption_show(caption);
        }
    }

    /* What the buttons do now. */
    const char *hint = paired ? "" : b.name;   /* not set up yet: the name a phone looks for */
    if (s_card) {
        hint = "";
    } else if (call) {
        hint = view == MUSE_VOICE_VIEW_LISTENING ? TUI_T("Release to send", "放開送出")
             : view == MUSE_VOICE_VIEW_THINKING || view == MUSE_VOICE_VIEW_SPEAKING || view == MUSE_VOICE_VIEW_WORKING
                   ? TUI_T("Hold:cut in 2x:end", "按住打斷 連按掛斷")
             : view == MUSE_VOICE_VIEW_ENDING ? ""
             : TUI_T("Hold:talk  2x:end", "按住說話 連按掛斷");
    } else if (paired && mode == MUSE_MODE_IDLE) {
#if CONFIG_MUSE_CALL_DOUBLE_PRESS
        hint = TUI_T("Hold:talk  2x:call", "按住說話 連按通話");
#else
        hint = TUI_T("Hold OK: talk", "按住 OK 說話");
#endif
    } else if (mode == MUSE_MODE_LISTENING) {
        hint = TUI_T("Release to send", "放開送出");
    }
    line_show(L_HINT, Y_HINT, TUI_CENTER, hint, TUI_DIM, false);
}

/* ─── The loop ──────────────────────────────────────────────────────────── */

static void apply_brightness(int pct)
{
    if (pct != s_brightness) {
        muse_board->set_brightness(pct);
        s_brightness = pct;
    }
}

static void ui_task(void *arg)
{
    (void)arg;
    bool menu = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, atomic_load(&s_paused) ? portMAX_DELAY : pdMS_TO_TICKS(atomic_load(&s_dark) ? 200 : TICK_MS));
        if (atomic_load(&s_paused)) {
            continue;
        }
        int64_t now_us = esp_timer_get_time();
        bool asleep = muse_state_asleep();
        if (asleep && !atomic_load(&s_dark)) {
            atomic_store(&s_dark, true);
            prompt_gone();   /* a setup prompt on a dark screen isn't on show: it arms again once lit */
            muse_menu_close();
            apply_brightness(0);
            if (muse_board->panel_sleep) {
                muse_board->panel_sleep(true);
            }
            continue;
        }
        if (!asleep && atomic_load(&s_dark)) {
            atomic_store(&s_dark, false);
            if (muse_board->panel_sleep) {
                muse_board->panel_sleep(false);
            }
            face_invalidate();
            muse_tui_menu_invalidate();
        }
        if (atomic_load(&s_dark)) {
            continue;
        }

        /* A prompt or a pairing code shows over the menu: the menu goes. */
        if (menu && (muse_link_state() == MUSE_LINK_CONFIRM || muse_voice_in_call())) {
            muse_menu_close();
        }
        bool closed = false;
        bool now_menu = muse_tui_menu_tick(now_us, &closed);
        if (now_menu && !menu) {
            prompt_gone();
        }
        if (closed || (menu && !now_menu)) {
            muse_tui_fill(0, TUI_H, TUI_BLACK);
            face_invalidate();
        }
        menu = now_menu;
        if (!menu) {
            face_tick(now_us);
        }
        int preview = atomic_load(&s_preview_brightness);
        apply_brightness(preview >= 0 ? preview : muse_settings_brightness());   /* after the first frame is drawn */
    }
}

/* ─── muse_ui.h ─────────────────────────────────────────────────────────── */

esp_err_t muse_ui_start(void)
{
    muse_link_set_prompt_ui();   /* the pairing card draws Link's prompt: each one arms once its lines are on the panel */
    esp_lcd_panel_io_handle_t io = NULL;
    s_panel = muse_tui_board_panel(&io);
    s_sent = xSemaphoreCreateBinary();
    s_band = heap_caps_malloc(TUI_W * BAND_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_panel || !io || !s_sent || !s_band) {
        ESP_LOGE(TAG, "no panel or memory");
        return ESP_FAIL;
    }
    const esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_sent };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io, &cbs, NULL));
    muse_tui_fill(0, TUI_H, TUI_BLACK);

    /* A page of reply: the caption's lines, in the half-cell ASCII font or the whole-cell CJK one. */
    muse_state_set_page((TUI_W - 2 * MARGIN) / (TUI_CELL / 2), CAPTION_LINES);
#if CONFIG_MUSE_CJK_FONT
    muse_state_set_cjk_page((TUI_W - 2 * MARGIN) / TUI_CELL, CAPTION_LINES);
#endif
    muse_state_show_presence(true);
    muse_tui_menu_init();
    if (xTaskCreatePinnedToCore(ui_task, "muse_tui", UI_STACK, NULL, MUSE_UI_PRIORITY, &s_task, MUSE_UI_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UI up: %dx%d text mode, %d-row strips", TUI_W, TUI_H, BAND_ROWS);
    return ESP_OK;
}

void muse_tui_display_pause(bool pause)
{
    atomic_store(&s_paused, pause);
    if (!pause && s_task) {
        xTaskNotifyGive(s_task);
    }
}

unsigned muse_tui_stack_free(void)
{
    return s_task ? (unsigned)uxTaskGetStackHighWaterMark(s_task) : 0;
}

bool muse_ui_dark(void)
{
    return atomic_load(&s_dark);
}

void muse_ui_page_name(char *buf, size_t n)
{
    strlcpy(buf, muse_menu_is_open() ? "menu" : "face", n);
}

bool muse_ui_face_active(void)
{
    return !muse_menu_is_open();
}

void muse_ui_show_face(void)
{
    muse_menu_close();
}

void muse_ui_show_volume_hint(int volume)
{
    atomic_store(&s_volume_hint, (volume < 0 ? 0 : volume > 100 ? 100 : volume) + 1);
}

void muse_ui_preview_brightness(int pct)
{
    atomic_store(&s_preview_brightness, pct);
}

bool muse_ui_card_shown(void)
{
    return s_card;
}

/* What the LVGL UI has and this one doesn't: touch, pages by name, images, the avatar's picture, snapshots. */
void muse_ui_app_brightness(int pct) { (void)pct; }
bool muse_ui_volume_swiping(void) { return false; }
bool muse_ui_has_hold_region(void) { return false; }
bool muse_ui_touch_swiped(void) { return false; }
bool muse_ui_swiping(void) { return false; }
void muse_ui_goto(const char *page) { (void)page; }
bool muse_ui_run_in_lvgl(void (*fn)(const char *arg), const char *arg) { (void)fn; (void)arg; return false; }
void muse_ui_cards_changed(void) {}
void muse_ui_set_swipe_enabled(bool enabled) { (void)enabled; }
bool muse_ui_text_size_applies(void) { return false; }
bool muse_ui_image_size(int *w, int *h) { (void)w; (void)h; return false; }
bool muse_ui_image_round(void) { return false; }
int muse_ui_image_bits(void) { return 0; }
void muse_ui_image_done(void) {}
bool muse_ui_image_draw(int x, int y, int w, int h, const uint16_t *pixels) { (void)x; (void)y; (void)w; (void)h; (void)pixels; return false; }
void muse_ui_image_hide(void) {}
void muse_ui_image_hide_after(int ms) { (void)ms; }
void muse_ui_face_bg_set(uint16_t *px) { heap_caps_free(px); }      /* takes it */
void muse_ui_face_plain_set(uint16_t *px) { heap_caps_free(px); }   /* takes it */
const void *muse_ui_face_image(uint32_t *ver) { (void)ver; return NULL; }
void muse_ui_camera_hint(bool visible) { (void)visible; }
bool muse_ui_update_prompt_shown(void) { return false; }
int muse_ui_rotation(void) { return 0; }

void muse_ui_request_snapshot(void)
{
    muse_console_write("\nSNAP OFF\n", 10);   /* so snap.py can say why */
}

void muse_ui_redraw_cost(int n, uint32_t *min_us, uint32_t *avg_us, uint32_t *max_us)
{
    (void)n;
    *min_us = *avg_us = *max_us = 0;
}
