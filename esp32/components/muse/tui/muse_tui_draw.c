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
 * What the text-mode UI draws, and nothing of where it goes or what it shows: lines of text and the face (a status
 * bar of icons, the pet, a state line, the caption and a line of note), a TUI_BAND_ROWS strip at a time into muse_tui_band,
 * each handed to muse_tui_band_send(). No ESP-IDF here, so tools/muse/tui_preview.sh builds this same file on a
 * computer and writes the screens out as pictures.
 *
 * Nothing is kept of the screen but a hash per part: a part is drawn again, whole, when what it shows changes.
 */
#include <stdio.h>
#include <string.h>

#include "muse_tui_priv.h"

uint16_t *muse_tui_band;

/* ─── Strips and text ───────────────────────────────────────────────────── */

static void band_fill(uint16_t color)
{
    for (int i = 0; i < TUI_W * TUI_BAND_ROWS; i++) {
        muse_tui_band[i] = color;
    }
}

void muse_tui_fill(int y0, int y1, uint16_t color)
{
    band_fill(color);
    for (int y = y0; y < y1; y += TUI_BAND_ROWS) {
        muse_tui_band_send(y, y1 - y < TUI_BAND_ROWS ? y1 - y : TUI_BAND_ROWS);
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
 * each way; each half is the font's pixel it falls in, so a glyph drawn half as large again (the fallback font) has
 * every third pixel a mean. The halves are counted from the pen and the line's top, not from the glyph's own box, so
 * every glyph of a line is sampled on the one grid. */
static void blit(const muse_tui_glyph_t *g, int pen, int line_y, const uint16_t lut[5])
{
    const int S = g->scale2;
    line_y -= g->top;
    const int fx0 = g->x, fx1 = g->x + g->w, fy0 = g->y, fy1 = g->y + g->h;
    const int dx0 = fx0 * S / 2, dx1 = (fx1 * S + 1) / 2;   /* the screen columns it can touch */
    for (int r = 0; r < TUI_BAND_ROWS; r++) {
        int dy = line_y + r;
        if (dy < 0) {
            continue;
        }
        int ya = 2 * dy / S, yb = (2 * dy + 1) / S;   /* the font rows of this screen row's two halves */
        if (yb < fy0 || ya >= fy1) {
            continue;
        }
        int sya = ya >= fy0 && ya < fy1 ? ya - fy0 : -1;
        int syb = yb >= fy0 && yb < fy1 ? yb - fy0 : -1;
        uint16_t *dst = muse_tui_band + r * TUI_W;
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
    const int top = 5, bottom = TUI_CELL - TUI_BASE;
    for (int r = 0; r < TUI_BAND_ROWS; r++) {
        int y = line_y + r;
        if (y < top || y > bottom) {
            continue;
        }
        uint16_t *dst = muse_tui_band + r * TUI_W;
        for (int x = pen + 1; x < pen + w - 1 && x < TUI_W; x++) {
            if (x >= 0 && (y == top || y == bottom || x == pen + 1 || x == pen + w - 2)) {
                dst[x] = fg;
            }
        }
    }
}

static void blit_text(int x, const char *text, const uint16_t lut[5], int line_y)
{
    for (uint32_t cp; (cp = muse_tui_utf8_next(&text)) && cp != '\n' && x < TUI_W;) {
        muse_tui_glyph_t g;
        if (muse_tui_glyph(cp, &g)) {
            blit(&g, x, line_y, lut);
            x += g.adv * g.scale2 / 2;
        } else {
            int w = muse_tui_cp_width(cp);
            blit_box(x, w, line_y, lut[4]);
            x += w;
        }
    }
}

static void rect(int by, int x, int y, int w, int h, uint16_t color);

static void line_draw(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg)
{
    if (x < 0) {
        x = (TUI_W - muse_tui_text_width(text)) / 2;
        x = x < 0 ? 0 : x;
    }
    int rx = right ? TUI_W - 16 - muse_tui_text_width(right) : 0;
    uint16_t lut[5], right_lut[5];
    ink_lut(fg, bg, lut);
    ink_lut(right_fg, bg, right_lut);
    for (int ly = 0; ly < TUI_CELL; ly += TUI_BAND_ROWS) {
        band_fill(bg);
        blit_text(x, text, lut, ly);
        if (right) {
            rect(y + ly, rx - 8, y, TUI_W, TUI_CELL, bg);   /* a long text stops short of it */
            blit_text(rx, right, right_lut, ly);
        }
        muse_tui_band_send(y + ly, TUI_BAND_ROWS);
    }
}

void muse_tui_line(int y, int x, const char *text, uint16_t fg, uint16_t bg)
{
    line_draw(y, x, text, fg, NULL, 0, bg);
}

void muse_tui_line2(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg)
{
    line_draw(y, x, text, fg, right, right_fg, bg);
}

/* The rectangle's part in the strip whose first row is screen row by. */
static void rect(int by, int x, int y, int w, int h, uint16_t color)
{
    for (int r = 0; r < TUI_BAND_ROWS; r++) {
        int sy = by + r;
        if (sy < y || sy >= y + h) {
            continue;
        }
        uint16_t *dst = muse_tui_band + r * TUI_W;
        for (int i = x < 0 ? 0 : x; i < x + w && i < TUI_W; i++) {
            dst[i] = color;
        }
    }
}

/* A small 1-bit picture, its rows' MSB the left pixel of w, each pixel px screen pixels square. */
static void bitmap(int by, int x, int y, const uint8_t *rows, int w, int h, int px, uint16_t color)
{
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++) {
            if (rows[j] & (0x80 >> i)) {
                rect(by, x + i * px, y + j * px, px, px, color);
            }
        }
    }
}

/* ─── The face ──────────────────────────────────────────────────────────── */

#define Y_STATUS 0
#define STATUS_H TUI_CELL
#define Y_PET 32
#define PET_SCALE 7
#define PET_PX (16 * PET_SCALE)
#define PET_BOB 4
#define Y_STATE 150
#define Y_CAPTION 180
#define Y_HINT 288
#define EDGE 14                     /* the icons keep this far from the panel's rounded corners */

enum { P_STATUS, P_PET, P_STATE, P_CAPTION, P_HINT = P_CAPTION + TUI_CAPTION_LINES, P_COUNT };
static uint32_t s_shown[P_COUNT];   /* what each part shows, hashed; 0: nothing known (draw it) */

static uint32_t hash(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}
#define HASH0 2166136261u
#define HASH_INT(h, v) hash(h, &(int){ (int)(v) }, sizeof(int))

void muse_tui_face_invalidate(void)
{
    memset(s_shown, 0, sizeof(s_shown));
}

/* Part slot at y shows a line of text: drawn if it didn't. */
static void line_show(int slot, int y, int x, const char *text, uint16_t fg)
{
    uint32_t h = hash(HASH0, text, strlen(text));
    h = HASH_INT(h, fg);
    h = HASH_INT(h, x);
    h = HASH_INT(h, y) | 1;
    if (h != s_shown[slot]) {
        muse_tui_line(y, x, text, fg, TUI_BLACK);
        s_shown[slot] = h;
    }
}

/* 16 rows of 16 pixels each, the MSB the left one (tools/muse/tui_pet.py draws them from ASCII art). */
static const uint16_t PET[TUI_PET_COUNT][16] = {
    [TUI_PET_IDLE] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_BLINK] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_LISTEN_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8181, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_LISTEN_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_THINK_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8c0d, 0x8c0d, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_THINK_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0xb031, 0xb031, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_SPEAK_A] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_SPEAK_B] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_ERROR] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9429, 0x8811, 0x9429, 0x8001, 0x8181, 0x8241, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_BYE] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_HAPPY] = { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8811, 0x9429, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    [TUI_PET_EGG] = { 0x0000, 0x03c0, 0x0420, 0x0810, 0x1008, 0x1008, 0x2004, 0x2804, 0x34a4, 0x2354, 0x200c, 0x2004, 0x1008, 0x0810, 0x07e0, 0x0000 },
};

static void pet_show(int frame, int bob, uint16_t color)
{
    uint32_t h = ((uint32_t)frame << 20 | (uint32_t)bob << 16 | color) + 1;
    if (h == s_shown[P_PET]) {
        return;
    }
    s_shown[P_PET] = h;
    const int x0 = (TUI_W - PET_PX) / 2;
    for (int y = 0; y < PET_PX + PET_BOB; y += TUI_BAND_ROWS) {   /* a little more than the pet: where it bobs */
        band_fill(TUI_BLACK);
        for (int r = 0; r < TUI_BAND_ROWS; r++) {
            int py = y + r - bob;
            if (py < 0 || py >= PET_PX) {
                continue;
            }
            uint16_t bits = PET[frame][py / PET_SCALE];
            uint16_t *dst = muse_tui_band + r * TUI_W + x0;
            for (int c = 0; c < 16; c++) {
                if (bits & (0x8000 >> c)) {
                    for (int i = 0; i < PET_SCALE; i++) {
                        dst[c * PET_SCALE + i] = color;
                    }
                }
            }
        }
        muse_tui_band_send(Y_PET + y, TUI_BAND_ROWS);
    }
}

/* The status bar: signal bars, a phone-setup mark, a call's clock and the battery. Pictures, no words. */
static void status_show(const muse_tui_face_t *f)
{
    static const uint8_t BT[10] = { 0x10, 0x18, 0x94, 0x58, 0x30, 0x30, 0x58, 0x94, 0x18, 0x10 };
    static const uint8_t BOLT[9] = { 0x10, 0x30, 0x60, 0xf8, 0x7c, 0x18, 0x30, 0x20, 0x40 };
    static const uint8_t CROSS[5] = { 0x88, 0x50, 0x20, 0x50, 0x88 };
    static const uint8_t BELL[10] = { 0x10, 0x38, 0x7c, 0x7c, 0x7c, 0x7c, 0xfe, 0xfe, 0x00, 0x10 };
    char clock[12] = "";
    if (f->call_secs >= 0) {
        snprintf(clock, sizeof(clock), "%d:%02d", f->call_secs / 60 % 100, f->call_secs % 60);
    }
    int sweep = f->wifi_busy ? (int)(f->beat % 4) : -1;
    uint32_t h = HASH_INT(HASH0, f->wifi_bars);
    h = HASH_INT(h, sweep);
    h = HASH_INT(h, f->ble << 1 | f->alarm);
    h = HASH_INT(h, f->battery_pct);
    h = HASH_INT(h, f->charging << 1 | f->usb);
    h = hash(h, clock, strlen(clock)) | 1;
    if (h == s_shown[P_STATUS]) {
        return;
    }
    s_shown[P_STATUS] = h;

    uint16_t lut[5];
    ink_lut(TUI_GREEN, TUI_BLACK, lut);
    const int clock_x = (TUI_W - muse_tui_text_width(clock)) / 2;
    const int bx = TUI_W - EDGE - 30, by0 = 7;   /* the battery: a 26 x 14 body and its cap */
    for (int y = 0; y < STATUS_H; y += TUI_BAND_ROWS) {
        band_fill(TUI_BLACK);
        /* Wi-Fi: four bars, as many lit as the signal is strong; one sweeping while it joins; a cross when off. */
        for (int i = 0; i < 4; i++) {
            int bh = 5 + 4 * i;
            bool lit = sweep >= 0 ? i == sweep : i < f->wifi_bars;
            rect(y, EDGE + i * 6, 22 - bh, 4, bh, lit ? TUI_TEXT : TUI_SELECTED);
        }
        if (f->wifi_bars < 0 && sweep < 0) {
            bitmap(y, EDGE + 26, 6, CROSS, 5, 5, 1, TUI_DANGER);
        }
        if (f->ble) {
            bitmap(y, EDGE + 36, 9, BT, 6, 10, 1, TUI_BLUE);
        }
        if (f->alarm) {
            bitmap(y, EDGE + (f->ble ? 48 : 36), 9, BELL, 7, 10, 1, TUI_YELLOW);
        }
        blit_text(clock_x, clock, lut, y);
        if (f->battery_pct >= 0 || f->usb) {
            uint16_t ink = f->battery_pct >= 0 && f->battery_pct < 15 ? TUI_DANGER : TUI_DIM;
            rect(y, bx, by0, 26, 14, ink);
            rect(y, bx + 1, by0 + 1, 24, 12, TUI_BLACK);
            rect(y, bx + 26, by0 + 4, 3, 6, ink);
            if (f->battery_pct >= 0) {
                int w = (22 * f->battery_pct + 50) / 100;
                uint16_t fill = f->battery_pct < 15 ? TUI_DANGER : f->battery_pct < 30 ? TUI_YELLOW : TUI_GREEN;
                rect(y, bx + 2, by0 + 2, w < 2 ? 2 : w, 10, fill);
            }
            if (f->charging || f->battery_pct < 0) {
                bitmap(y, bx - 9, by0 + 2, BOLT, 6, 9, 1, TUI_YELLOW);
            }
        }
        muse_tui_band_send(Y_STATUS + y, TUI_BAND_ROWS);
    }
}

/* The line under the pet: how loud the caller is while Muse listens, else a few words on what is going on. */
#define METER_SEGS 14
static void state_show(const muse_tui_face_t *f)
{
    if (f->meter < 0) {
        line_show(P_STATE, Y_STATE, TUI_CENTER, f->label, f->color);
        return;
    }
    uint32_t h = ((uint32_t)(f->meter + 1) << 16 | 0x8000) + 1;
    if (h == s_shown[P_STATE]) {
        return;
    }
    s_shown[P_STATE] = h;
    const int seg = 10, gap = 4, span = METER_SEGS * (seg + gap) - gap, x0 = (TUI_W - span) / 2;
    for (int y = 0; y < TUI_CELL; y += TUI_BAND_ROWS) {
        band_fill(TUI_BLACK);
        for (int i = 0; i < METER_SEGS; i++) {
            int rank = (2 * i - (METER_SEGS - 1)) / 2;
            rank = rank < 0 ? -rank : rank;
            bool on = rank < (f->meter + 1) / 2;
            int bh = on ? 16 - rank : 4;   /* taller in the middle, as a voice looks */
            rect(Y_STATE + y, x0 + i * (seg + gap), Y_STATE + (TUI_CELL - bh) / 2, seg, bh, on ? TUI_GREEN : TUI_SELECTED);
        }
        muse_tui_band_send(Y_STATE + y, TUI_BAND_ROWS);
    }
}

/* A character written without spaces around it (hanzi, kana, their punctuation, the fullwidth forms): a line may
 * end before or after one. */
static bool wide_cp(uint32_t cp)
{
    return (cp >= 0x2E80 && cp <= 0x9FFF) || (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFF00 && cp <= 0xFFEF);
}

/* ...but not before one of these: a line doesn't start with closing punctuation. */
static bool closes(uint32_t cp)
{
    static const uint16_t CLOSING[] = { 0x3001, 0x3002, 0xFF0C, 0xFF01, 0xFF1F, 0xFF1A, 0xFF1B, 0x300D, 0x300F, 0xFF09,
                                        0x3011, 0x300B, 0x2026 };
    for (size_t i = 0; i < sizeof(CLOSING) / sizeof(CLOSING[0]); i++) {
        if (cp == CLOSING[i]) {
            return true;
        }
    }
    return cp == ',' || cp == '.' || cp == '!' || cp == '?' || cp == ')' || cp == ':' || cp == ';';
}

const char *muse_tui_wrap(const char *text, int w, char *out, size_t cap)
{
    /* brk: the last place the line may end, and whether a space there is dropped. Between words that is a space;
     * around a wide character it is anywhere, so Latin words among hanzi fill the line like any other text and only
     * a word itself is kept whole. */
    const char *start = text, *p = text, *brk = NULL, *end, *next;
    int brk_skip = 0, used = 0;
    uint32_t prev = 0;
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
        if (cp == ' ') {
            brk = at;
            brk_skip = 1;
        } else if (at > start && (wide_cp(cp) || wide_cp(prev)) && !closes(cp) && prev != ' ') {
            brk = at;
            brk_skip = 0;
        }
        int cw = muse_tui_cp_width(cp);
        if (used + cw > w || (size_t)(p - start) >= cap) {
            if (brk) {
                end = brk;
                next = brk + brk_skip;
            } else {
                end = next = at;   /* one word longer than the line: cut where it runs out */
            }
            break;
        }
        used += cw;
        prev = cp;
    }
    size_t n = (size_t)(end - start);
    memcpy(out, start, n);
    out[n] = '\0';
    return next > start ? next : start + 1;   /* always onwards */
}

/* The caption's lines move with their number (and the card has its own places): when they do, what was drawn where
 * no line is now goes first. */
static void caption_place(int place)
{
    static int s_place = -2;
    if (place != s_place || !s_shown[P_CAPTION]) {
        s_place = place;
        muse_tui_fill(Y_CAPTION, Y_CAPTION + TUI_CAPTION_LINES * TUI_CELL, TUI_BLACK);
        memset(&s_shown[P_CAPTION], 0, TUI_CAPTION_LINES * sizeof(s_shown[0]));
    }
}

/* The caption: up to TUI_CAPTION_LINES lines, in the middle of their space when there are fewer. A line or two is
 * centred (a status, a short answer); more reads from the left. A reply as it comes keeps to the top left whatever
 * its length, and draws every line (an empty one where a longer page had text). */
static void caption_show(const char *caption, bool reply)
{
    const int w = TUI_W - 2 * TUI_MARGIN;
    char line[64];
    int n = 0;
    for (const char *p = caption; *p && n < TUI_CAPTION_LINES; n++) {
        p = muse_tui_wrap(p, w, line, sizeof(line));
    }
    bool center = !reply && n <= 2;
    int y0 = Y_CAPTION + (reply ? 0 : (TUI_CAPTION_LINES - (n ? n : 1)) * TUI_CELL / 2);
    y0 -= (y0 - Y_CAPTION) % TUI_BAND_ROWS;
    caption_place(y0);
    const char *p = caption;
    for (int i = 0; i < (reply ? TUI_CAPTION_LINES : n ? n : 1); i++) {
        line[0] = '\0';
        if (*p) {
            p = muse_tui_wrap(p, w, line, sizeof(line));
        }
        line_show(P_CAPTION + i, y0 + i * TUI_CELL, center ? TUI_CENTER : TUI_MARGIN, line, TUI_TEXT);
    }
}

/* Link's setup prompt or a phone's pairing code, on the caption's lines. */
static void card_show(const char *const lines[TUI_CAPTION_LINES])
{
    static const uint16_t INK[TUI_CAPTION_LINES] = { TUI_ACCENT, TUI_TEXT, TUI_DIM };
    caption_place(-1);
    for (int i = 0; i < TUI_CAPTION_LINES; i++) {
        line_show(P_CAPTION + i, Y_CAPTION + i * TUI_CELL, TUI_CENTER, lines[i] ? lines[i] : "", INK[i]);
    }
}

/* The bottom line: centred if it fits, else run across, x pixels on, with a second copy following the first. */
static void info_show(const char *text, int x, uint16_t fg)
{
    int w = muse_tui_text_width(text);
    if (w <= TUI_W - 2 * TUI_MARGIN) {
        line_show(P_HINT, Y_HINT, TUI_CENTER, text, fg);
        return;
    }
    uint32_t h = hash(HASH0, text, strlen(text));
    h = HASH_INT(h, fg);
    h = HASH_INT(h, -2 - x) | 1;
    if (h == s_shown[P_HINT]) {
        return;
    }
    s_shown[P_HINT] = h;
    uint16_t lut[5];
    ink_lut(fg, TUI_BLACK, lut);
    x %= w + TUI_TICKER_GAP;
    for (int ly = 0; ly < TUI_CELL; ly += TUI_BAND_ROWS) {
        band_fill(TUI_BLACK);
        blit_text(TUI_MARGIN - x, text, lut, ly);
        blit_text(TUI_MARGIN - x + w + TUI_TICKER_GAP, text, lut, ly);
        muse_tui_band_send(Y_HINT + ly, TUI_BAND_ROWS);
    }
}

void muse_tui_face_draw(const muse_tui_face_t *f)
{
    status_show(f);
    pet_show(f->pet, f->bob ? PET_BOB : 0, f->color);
    state_show(f);
    if (f->card[0]) {
        card_show(f->card);
    } else {
        caption_show(f->caption ? f->caption : "", f->caption_reply);
    }
    info_show(f->info ? f->info : "", f->info_x, f->info_dim ? TUI_DIM : TUI_ACCENT);
}
