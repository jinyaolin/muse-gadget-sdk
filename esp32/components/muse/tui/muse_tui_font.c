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

/* The text-mode UI's glyphs, read out of LVGL-format fonts with LVGL's font types only (muse_tui_lvgl_font.h): Noto
 * Sans TC at 24 px (muse_tui_font_24.c: ASCII, punctuation, kana and the 5401 common hanzi) and, with
 * CONFIG_MUSE_CJK_FONT, GNU Unifont's 16 px bitmaps half as large again for every other CJK character. Both 1 bit per
 * pixel, uncompressed. */
#include "muse_tui_lvgl_font.h"

#include "sdkconfig.h"
#include "muse_tui_priv.h"

extern const lv_font_t muse_tui_font_24;
#if CONFIG_MUSE_CJK_FONT
extern const lv_font_t muse_font_cjk_16;
#define FALLBACK_PX 16
#endif

static int glyph_id(const lv_font_fmt_txt_dsc_t *d, uint32_t cp)
{
    for (int i = 0; i < (int)d->cmap_num; i++) {
        const lv_font_fmt_txt_cmap_t *c = &d->cmaps[i];
        if (cp < c->range_start || cp >= c->range_start + c->range_length) {
            continue;
        }
        uint32_t rel = cp - c->range_start;
        switch (c->type) {
        case LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY:
            return c->glyph_id_start + (int)rel;
        case LV_FONT_FMT_TXT_CMAP_FORMAT0_FULL:
            return c->glyph_id_start + ((const uint8_t *)c->glyph_id_ofs_list)[rel];
        default: {   /* the sparse ones: rel is in the sorted unicode_list, or the font hasn't it */
            int lo = 0, hi = (int)c->list_length - 1;
            while (lo <= hi) {
                int mid = (lo + hi) / 2;
                if (c->unicode_list[mid] == rel) {
                    return c->glyph_id_start + (c->type == LV_FONT_FMT_TXT_CMAP_SPARSE_TINY
                                                    ? mid : ((const uint16_t *)c->glyph_id_ofs_list)[mid]);
                }
                if (c->unicode_list[mid] < rel) {
                    lo = mid + 1;
                } else {
                    hi = mid - 1;
                }
            }
            return 0;
        }
        }
    }
    return 0;
}

/* The font's glyph of cp, in a line box box_h rows high whose baseline is base rows up from its bottom. */
static bool from_font(const lv_font_t *font, uint32_t cp, int box_h, int base, muse_tui_glyph_t *g)
{
    const lv_font_fmt_txt_dsc_t *d = (const lv_font_fmt_txt_dsc_t *)font->dsc;
    int id = glyph_id(d, cp);
    if (!id || d->bpp != 1) {
        return false;
    }
    const lv_font_fmt_txt_glyph_dsc_t *gd = &d->glyph_dsc[id];
    g->bits = d->glyph_bitmap + gd->bitmap_index;
    g->w = gd->box_w;
    g->h = gd->box_h;
    g->x = (int8_t)(gd->ofs_x);
    g->adv = (uint8_t)((gd->adv_w + 8) / 16);
    int top = box_h - base - gd->ofs_y - gd->box_h, max = box_h - g->h;
    g->y = (int8_t)(top < 0 ? 0 : top > max && max >= 0 ? max : top);
    g->scale2 = 2;
    g->top = 0;
    return true;
}

bool muse_tui_glyph(uint32_t cp, muse_tui_glyph_t *g)
{
    if (from_font(&muse_tui_font_24, cp, TUI_CELL, TUI_BASE, g)) {
        return true;
    }
#if CONFIG_MUSE_CJK_FONT
    if (cp >= 0x80 && from_font(&muse_font_cjk_16, cp, FALLBACK_PX, 2, g)) {
        g->scale2 = 3;                                    /* 16 px drawn as 24 */
        g->top = (TUI_CELL - FALLBACK_PX * 3 / 2) / 2;
        return true;
    }
#endif
    return false;
}

uint32_t muse_tui_utf8_next(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = p[0];
    if (!c) {
        return 0;
    }
    int n = c < 0x80 ? 0 : c >= 0xC2 && c <= 0xDF ? 1 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xF0 && c <= 0xF4 ? 3 : -1;
    if (n <= 0) {
        *s += 1;
        return n < 0 ? '?' : c;
    }
    uint32_t cp = c & (0x3F >> n);
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            *s += 1;
            return '?';
        }
        cp = cp << 6 | (p[i] & 0x3F);
    }
    *s += n + 1;
    return cp;
}

int muse_tui_cp_width(uint32_t cp)
{
    muse_tui_glyph_t g;
    if (muse_tui_glyph(cp, &g)) {
        return g.adv * g.scale2 / 2;
    }
    return cp < 0x80 ? TUI_EM / 2 : TUI_EM;
}

int muse_tui_text_width(const char *text)
{
    int w = 0;
    for (uint32_t cp; (cp = muse_tui_utf8_next(&text)) && cp != '\n';) {
        w += muse_tui_cp_width(cp);
    }
    return w;
}
