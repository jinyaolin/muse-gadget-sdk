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
#include <stdint.h>

#define TUI_W 240
#define TUI_H 320
/* The fonts are 16 px ones, drawn TUI_SCALE2 halves as large: 2 as they are, 3 half as large again (a pixel between
 * two of the font's is their mean), 4 twice. */
#define TUI_FONT_PX 16
#define TUI_SCALE2 3
#define TUI_PX(v) ((v) * TUI_SCALE2 / 2)
#define TUI_CELL TUI_PX(TUI_FONT_PX)   /* a text line's height; a CJK glyph's width, and twice an ASCII one's */

/* RGB565 as the panel takes it (big-endian on the wire). */
#define TUI_RGB(r, g, b) ((uint16_t)__builtin_bswap16((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))))
#define TUI_BLACK TUI_RGB(0, 0, 0)
#define TUI_TEXT TUI_RGB(0xf2, 0xef, 0xff)
#define TUI_DIM TUI_RGB(0x8b, 0x84, 0xa8)
#define TUI_ACCENT TUI_RGB(0xa7, 0x7d, 0xff)
#define TUI_SELECTED TUI_RGB(0x2e, 0x25, 0x52)
#define TUI_DANGER TUI_RGB(0xff, 0x5c, 0x5c)
#define TUI_GREEN TUI_RGB(0x6c, 0xe5, 0x8a)
#define TUI_YELLOW TUI_RGB(0xff, 0xd7, 0x5e)
#define TUI_BLUE TUI_RGB(0x5e, 0xb4, 0xff)

/* A glyph in a TUI_FONT_PX-high line, in the font's own pixels (the drawing scales them): 1 bit per pixel, rows packed
 * end to end from the MSB. */
typedef struct {
    const uint8_t *bits;
    uint8_t w, h;       /* the bitmap's box */
    int8_t x, y;        /* its top left, from the pen and the line's top */
    uint8_t adv;        /* the pen's advance */
    uint8_t yscale;     /* each bitmap row drawn this many times (the 8 px ASCII font: 2) */
} muse_tui_glyph_t;

/* The glyph of cp: ASCII half a cell wide (or a whole one with wide), CJK a cell. False where no font has it (drawn as
 * a box). */
bool muse_tui_glyph(uint32_t cp, bool wide, muse_tui_glyph_t *g);
/* The next codepoint of UTF-8 *s, advancing it; a bad byte reads as '?'. 0 at the end. */
uint32_t muse_tui_utf8_next(const char **s);
/* A codepoint's width in pixels. */
int muse_tui_cp_width(uint32_t cp, bool wide);
/* The text's width up to its end or a newline. */
int muse_tui_text_width(const char *text, bool wide);

/* One line of text, drawn at once: the whole TUI_W x TUI_CELL strip at y, in bg, the text at x (or centred, x < 0). */
#define TUI_CENTER (-1)
void muse_tui_line(int y, int x, const char *text, uint16_t fg, uint16_t bg, bool wide);
/* The same with a second text against the right edge (a menu row's value). */
void muse_tui_line2(int y, int x, const char *text, uint16_t fg, const char *right, uint16_t right_fg, uint16_t bg);
/* Rows [y0, y1) in one colour. */
void muse_tui_fill(int y0, int y1, uint16_t color);

/* The menu (muse_tui_menu.c). Its keys queue from any task (muse_menu_key). */
void muse_tui_menu_init(void);
/* Handles queued keys; true while the menu covers the face. *closed: it left in this tick, so the face draws whole. */
bool muse_tui_menu_tick(int64_t now_us, bool *closed);
/* The screen was cleared under it (a wake): everything draws again. */
void muse_tui_menu_invalidate(void);

/* The UI's own labels: English, or Traditional Chinese with CONFIG_MUSE_UI_TEXT_ZH_TW. */
#if CONFIG_MUSE_UI_TEXT_ZH_TW
#define TUI_T(en, zh) zh
#else
#define TUI_T(en, zh) en
#endif
