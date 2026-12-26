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

/* The text-mode UI's glyphs, read out of LVGL-format fonts with LVGL's font types only (muse_tui_lvgl_font.h): unscii
 * for ASCII (8 px drawn twice as tall, or 16 px for headings) and, with CONFIG_MUSE_CJK_FONT, GNU Unifont's 16 px CJK.
 * All 1 bit per pixel, uncompressed, their ranges FORMAT0_TINY. */
#include "muse_tui_lvgl_font.h"

#include "sdkconfig.h"
#include "muse_tui_priv.h"

extern const lv_font_t lv_font_unscii_8, lv_font_unscii_16;
#if CONFIG_MUSE_CJK_FONT
extern const lv_font_t muse_font_cjk_16;
#endif

static int glyph_id(const lv_font_fmt_txt_dsc_t *d, uint32_t cp)
{
    int lo = 0, hi = (int)d->cmap_num - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const lv_font_fmt_txt_cmap_t *c = &d->cmaps[mid];
        if (cp < c->range_start) {
            hi = mid - 1;
        } else if (cp >= c->range_start + c->range_length) {
            lo = mid + 1;
        } else {
            return c->type == LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY ? c->glyph_id_start + (int)(cp - c->range_start) : 0;
        }
    }
    return 0;
}

static bool from_font(const lv_font_t *font, uint32_t cp, int yscale, muse_tui_glyph_t *g)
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
    g->yscale = (uint8_t)yscale;
    /* The box's top from the line's: the line is TUI_FONT_PX high whatever the font's own (17 for a 16 px one). */
    int top = ((int)font->line_height - (int)font->base_line - gd->ofs_y - gd->box_h) * yscale;
    int over = (int)font->line_height * yscale - TUI_FONT_PX;
    top -= over > 0 ? over : 0;
    int max = TUI_FONT_PX - g->h * yscale;
    g->y = (int8_t)(top < 0 ? 0 : top > max && max >= 0 ? max : top);
    return true;
}

bool muse_tui_glyph(uint32_t cp, bool wide, muse_tui_glyph_t *g)
{
    if (cp < 0x80) {
        return wide ? from_font(&lv_font_unscii_16, cp, 1, g) : from_font(&lv_font_unscii_8, cp, 2, g);
    }
#if CONFIG_MUSE_CJK_FONT
    if (from_font(&muse_font_cjk_16, cp, 1, g)) {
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

int muse_tui_cp_width(uint32_t cp, bool wide)
{
    return cp < 0x80 ? (wide ? TUI_CELL : TUI_CELL / 2) : TUI_CELL;
}

int muse_tui_text_width(const char *text, bool wide)
{
    int w = 0;
    for (uint32_t cp; (cp = muse_tui_utf8_next(&text)) && cp != '\n';) {
        w += muse_tui_cp_width(cp, wide);
    }
    return w;
}
