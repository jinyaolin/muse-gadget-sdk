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

#pragma once
/* What the text-mode UI's files share (CONFIG_MUSE_UI_TEXT): muse_tui.c draws, muse_tui_menu.c is the button menu,
 * muse_tui_font.c reads the glyphs. UI task only unless a comment says otherwise. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "muse_tui_skin.h"

#define TUI_W 240
#define TUI_H 320
/* The text is Noto Sans TC at 24 px (muse_tui_font_24.c): a hanzi is TUI_EM wide, Latin letters as wide as each is.
 * A line is TUI_CELL high, its baseline TUI_BASE rows up from its bottom. */
#define TUI_EM 24
#define TUI_CELL 28
#define TUI_BASE 6

/* RGB565 as the panel takes it (big-endian on the wire). */
#define TUI_RGB(r, g, b) ((uint16_t)__builtin_bswap16((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))))
/* The screen's colours are the look's (muse_tui_skin.h), which Muse may change: none of them is a constant. */
#define TUI_BLACK (muse_tui_pal[TUI_PAL_BG])
#define TUI_TEXT (muse_tui_pal[TUI_PAL_TEXT])
#define TUI_DIM (muse_tui_pal[TUI_PAL_DIM])
#define TUI_ACCENT (muse_tui_pal[TUI_PAL_ACCENT])
#define TUI_SELECTED (muse_tui_pal[TUI_PAL_SELECTED])
#define TUI_DANGER (muse_tui_pal[TUI_PAL_DANGER])
#define TUI_GREEN (muse_tui_pal[TUI_PAL_GREEN])
#define TUI_YELLOW (muse_tui_pal[TUI_PAL_YELLOW])
#define TUI_BLUE (muse_tui_pal[TUI_PAL_BLUE])

/* A glyph in a line: 1 bit per pixel, rows packed end to end from the MSB. x, y and adv are in the bitmap's own
 * pixels, each of which is scale2 halves of a screen pixel (2: as it is; 3: half as large again, for the 16 px
 * fallback font, where a pixel between two of the font's is their mean). */
typedef struct {
    const uint8_t *bits;
    uint8_t w, h;       /* the bitmap's box */
    int8_t x, y;        /* its top left, from the pen and the line's top */
    uint8_t adv;        /* the pen's advance */
    uint8_t scale2;
    int8_t top;         /* screen rows the scaled line box sits below the line's top */
} muse_tui_glyph_t;

/* The glyph of cp. False where no font has it (drawn as a box). */
bool muse_tui_glyph(uint32_t cp, muse_tui_glyph_t *g);
/* The next codepoint of UTF-8 *s, advancing it; a bad byte reads as '?'. 0 at the end. */
uint32_t muse_tui_utf8_next(const char **s);
/* A codepoint's width in screen pixels. */
int muse_tui_cp_width(uint32_t cp);
/* The text's width up to its end or a newline. */
int muse_tui_text_width(const char *text);

/* The strip everything is drawn in, TUI_W x TUI_BAND_ROWS pixels, and where a finished one goes: whoever owns the
 * panel sets the one and provides the other (muse_tui.c; the preview tool on a computer). */
#define TUI_BAND_ROWS 4
extern uint16_t *muse_tui_band;
void muse_tui_band_send(int y, int rows);

/* One line of text, drawn at once: the whole TUI_W x TUI_CELL strip at y, in bg, the text at x (or centred, x < 0). */
#define TUI_CENTER (-1)
#define TUI_MARGIN 8
void muse_tui_line(int y, int x, const char *text, uint16_t fg, uint16_t bg);
/* The same with a second text against the right edge (a menu row's value). */
void muse_tui_line2(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg);
/* Rows [y0, y1) in one colour. */
void muse_tui_fill(int y0, int y1, uint16_t color);
/* The next line of text that fits w pixels, into out: broken at a space if it can be, else between characters (as
 * CJK breaks). Returns where the following line starts. */
const char *muse_tui_wrap(const char *text, int w, char *out, size_t cap);

/* The face (muse_tui_draw.c): everything it shows, as plain values. */
enum {
    TUI_PET_IDLE, TUI_PET_BLINK, TUI_PET_LISTEN_A, TUI_PET_LISTEN_B, TUI_PET_THINK_A, TUI_PET_THINK_B,
    TUI_PET_SPEAK_A, TUI_PET_SPEAK_B, TUI_PET_ERROR, TUI_PET_BYE, TUI_PET_HAPPY, TUI_PET_EGG, TUI_PET_COUNT,
};
#define TUI_CAPTION_LINES 3
#define TUI_METER_MAX 14
typedef struct {
    /* The status bar. */
    int8_t wifi_bars;       /* 0 to 4 lit; -1: off or no network (a cross) */
    bool wifi_busy;         /* joining: one bar sweeps */
    bool ble;               /* phone setup is on */
    bool alarm;             /* an alarm is set */
    int8_t battery_pct;     /* -1: not known */
    bool charging, usb;
    int call_secs;          /* a call's length so far; -1: no call */
    uint32_t beat;          /* a counter for what moves */
    /* The pet and the line under it. */
    uint8_t pet;            /* TUI_PET_ */
    bool bob;
    uint16_t color;         /* the pet's and the label's */
    const char *label;      /* "" when all is well: the pet says so */
    int8_t meter;           /* 0 to TUI_METER_MAX in place of the label while Muse listens; -1: the label */
    /* The caption, or a card's three lines in its place (card[0] set). */
    const char *caption;
    bool caption_reply;     /* Muse's words as they come: from the top left, so they don't move as they grow */
    const char *card[TUI_CAPTION_LINES];
    /* The bottom line: a note (Muse's, the clock). One that doesn't fit runs across as a ticker, info_x pixels on. */
    const char *info;
    int info_x;
    bool info_dim;          /* the clock, or anything else that is only there */
} muse_tui_face_t;
/* A ticker's copies of its text are this far apart. */
#define TUI_TICKER_GAP 60
/* Draws what changed since the last call. */
void muse_tui_face_draw(const muse_tui_face_t *f);
/* The screen was cleared under it: everything draws again. */
void muse_tui_face_invalidate(void);

/* The menu (muse_tui_menu.c). Its keys queue from any task (muse_menu_key). */
void muse_tui_menu_init(void);
/* Handles queued keys; true while the menu covers the face. *closed: it left in this tick, so the face draws whole. */
bool muse_tui_menu_tick(int64_t now_us, bool *closed);
/* The screen was cleared under it (a wake): everything draws again. */
void muse_tui_menu_invalidate(void);
/* The menu's review page shows: the talk so far, which a call doesn't close and the talk key doesn't pick from. */
bool muse_tui_menu_reviewing(void);

/* The UI's own labels: English, or Traditional Chinese with CONFIG_MUSE_UI_TEXT_ZH_TW. */
#if CONFIG_MUSE_UI_TEXT_ZH_TW
#define TUI_T(en, zh) zh
#else
#define TUI_T(en, zh) en
#endif
