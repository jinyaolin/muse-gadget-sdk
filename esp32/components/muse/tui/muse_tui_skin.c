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

/* The pet's look as Muse may change it (muse_tui_skin.h). No ESP-IDF but for the keeping: the preview tool builds it. */
#include "muse_tui_skin.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RGB(r, g, b) ((uint16_t)__builtin_bswap16((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))))

static const uint16_t PAL0[TUI_PAL_COUNT] = {
    RGB(0, 0, 0), RGB(0xf2, 0xef, 0xff), RGB(0x8b, 0x84, 0xa8), RGB(0xa7, 0x7d, 0xff), RGB(0x2e, 0x25, 0x52),
    RGB(0xff, 0x5c, 0x5c), RGB(0x6c, 0xe5, 0x8a), RGB(0xff, 0xd7, 0x5e), RGB(0x5e, 0xb4, 0xff),
};
uint16_t muse_tui_pal[TUI_PAL_COUNT] = {
    RGB(0, 0, 0), RGB(0xf2, 0xef, 0xff), RGB(0x8b, 0x84, 0xa8), RGB(0xa7, 0x7d, 0xff), RGB(0x2e, 0x25, 0x52),
    RGB(0xff, 0x5c, 0x5c), RGB(0x6c, 0xe5, 0x8a), RGB(0xff, 0xd7, 0x5e), RGB(0x5e, 0xb4, 0xff),
};
static const char *const PAL_NAME[TUI_PAL_COUNT] = { "bg", "text", "dim", "accent", "selected", "danger", "green",
                                                     "yellow", "blue" };

/* 16 rows of 16 pixels each, the MSB the left one (tools/muse/tui_pet.py draws them from ASCII art). x1 to x4 start
 * as the idle one. */
#define BUILT_IN 12
static const uint16_t PET[BUILT_IN][16] = {
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8241, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8181, 0x8181, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9c39, 0x9429, 0x9c39, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8c0d, 0x8c0d, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0xb031, 0xb031, 0x8001, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x9819, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x9429, 0x8811, 0x9429, 0x8001, 0x8181, 0x8241, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8001, 0x9819, 0x8001, 0x8001, 0x83c1, 0x4002, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x300c, 0x4812, 0x47e2, 0x4002, 0x8001, 0x8811, 0x9429, 0x8001, 0x83c1, 0x8241, 0x43c2, 0x4002, 0x300c, 0x0ff0, 0x0000 },
    { 0x0000, 0x03c0, 0x0420, 0x0810, 0x1008, 0x1008, 0x2004, 0x2804, 0x34a4, 0x2354, 0x200c, 0x2004, 0x1008, 0x0810, 0x07e0, 0x0000 },
};
static const char *const SLOT_NAME[TUI_SKIN_SLOTS] = { "idle", "blink", "listen1", "listen2", "think1", "think2",
                                                       "speak1", "speak2", "error", "bye", "happy", "egg",
                                                       "x1", "x2", "x3", "x4" };
static const char *const EVENT_NAME[TUI_EV_COUNT] = { "wake", "call", "bye", "talk", "reply", "alarm", "notify",
                                                      "charge", "low", "hour", "idle" };

/* A changed look: one block, kept as it is (SKIN_VERSION with its layout). */
#define SKIN_VERSION 1
typedef struct {
    uint8_t version;
    uint8_t changed[2];                  /* slots that aren't the built-in ones, a bit each */
    struct {
        uint8_t a, b, secs;
        uint16_t color;
    } rule[TUI_EV_COUNT];
    uint16_t pal[TUI_PAL_COUNT];
    uint16_t frame[TUI_SKIN_SLOTS][16];
    char label[TUI_EV_COUNT][TUI_SKIN_LABEL_MAX];
} skin_t;

static skin_t *s_skin;
static uint32_t s_version;

static const uint16_t *built_in(int slot)
{
    return PET[slot < BUILT_IN ? slot : 0];
}

const uint16_t *muse_tui_skin_frame(int slot)
{
    if (slot < 0 || slot >= TUI_SKIN_SLOTS) {
        slot = 0;
    }
    return s_skin ? s_skin->frame[slot] : built_in(slot);
}

uint32_t muse_tui_skin_version(void)
{
    return s_version;
}

static void defaults(skin_t *k);

static skin_t *skin(void)
{
    if (!s_skin) {
        skin_t *k = malloc(sizeof(*k));
        if (!k) {
            return NULL;
        }
        defaults(k);
        s_skin = k;
    }
    return s_skin;
}

static void defaults(skin_t *k)
{
    memset(k, 0, sizeof(*k));
    k->version = SKIN_VERSION;
    memcpy(k->pal, PAL0, sizeof(k->pal));
    for (int i = 0; i < TUI_SKIN_SLOTS; i++) {
        memcpy(k->frame[i], built_in(i), sizeof(k->frame[i]));
    }
}

/* The block stays (the UI task may be drawing from it) until the next start, which finds nothing kept. */
static void reset(void)
{
    memcpy(muse_tui_pal, PAL0, sizeof(PAL0));
    if (s_skin) {
        defaults(s_skin);
    }
}

__attribute__((unused)) static bool built_in_look(void)
{
    skin_t *was = s_skin, *plain = was ? malloc(sizeof(*plain)) : NULL;
    bool same = !was;
    if (plain) {
        defaults(plain);
        same = !memcmp(plain, was, sizeof(*plain));
        free(plain);
    }
    return same;
}

static int name_of(const char *name, const char *const *names, int n)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(name, names[i])) {
            return i;
        }
    }
    return -1;
}

int muse_tui_skin_slot(const char *name)
{
    return name_of(name, SLOT_NAME, TUI_SKIN_SLOTS);
}

int muse_tui_skin_event(const char *name)
{
    return name_of(name, EVENT_NAME, TUI_EV_COUNT);
}

const char *muse_tui_skin_slot_name(int slot)
{
    return slot >= 0 && slot < TUI_SKIN_SLOTS ? SLOT_NAME[slot] : "?";
}

bool muse_tui_skin_rule(int event, muse_tui_react_t *out)
{
    const skin_t *k = s_skin;
    if (!k || event < 0 || event >= TUI_EV_COUNT || !k->rule[event].secs) {
        return false;
    }
    *out = (muse_tui_react_t){ k->rule[event].a, k->rule[event].b, k->rule[event].secs, k->rule[event].color,
                               k->label[event] };
    return true;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                                                                        : -1;
}

/* RRGGBB, as the panel takes it. */
static bool color_of(const char *t, uint16_t *out)
{
    int v[6];
    for (int i = 0; i < 6; i++) {
        if ((v[i] = hex_digit(t[i])) < 0) {
            return false;
        }
    }
    if (t[6]) {
        return false;
    }
    *out = RGB(v[0] << 4 | v[1], v[2] << 4 | v[3], v[4] << 4 | v[5]);
    return true;
}

void muse_tui_skin_hex(uint16_t color, char out[7])
{
    uint16_t v = __builtin_bswap16(color);
    snprintf(out, 7, "%02x%02x%02x", (v >> 11) * 255 / 31, ((v >> 5) & 63) * 255 / 63, (v & 31) * 255 / 31);
}

/* The next word of a statement into tok: up to white space, or all of a "quoted" one. False at the statement's end
 * (a newline, a ';' or the script's), which *p stays on. */
static bool word(const char **p, char *tok, size_t cap, bool *quoted)
{
    const char *s = *p;
    while (*s == ' ' || *s == '\t' || *s == '\r') {
        s++;
    }
    size_t n = 0;
    *quoted = *s == '"';
    if (*quoted) {
        for (s++; *s && *s != '"' && *s != '\n'; s++) {
            if (n + 1 < cap) {
                tok[n++] = *s;
            }
        }
        if (*s == '"') {
            s++;
        }
    } else {
        for (; *s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n' && *s != ';'; s++) {
            if (n + 1 < cap) {
                tok[n++] = *s;
            }
        }
    }
    tok[n] = '\0';
    *p = s;
    return n || *quoted;
}

/* A word of a pet's rows, which newlines don't end. */
static bool row_word(const char **p, char *tok, size_t cap)
{
    while (**p == '\n' || **p == ' ' || **p == '\t' || **p == '\r') {
        (*p)++;
    }
    bool q;
    return word(p, tok, cap, &q);
}

bool muse_tui_skin_apply(const char *script, char *err, size_t cap)
{
    const char *p = script;
    char tok[68], arg[68];
    bool q;
    const char *why = NULL;
    int at = 0;
    while (!why) {
        while (*p == '\n' || *p == ';' || *p == ' ' || *p == '\t' || *p == '\r') {
            p++;
        }
        if (!*p) {
            break;
        }
        at++;
        if (*p == '#') {
            while (*p && *p != '\n') {
                p++;
            }
            continue;
        }
        word(&p, tok, sizeof(tok), &q);
        if (!strcmp(tok, "reset")) {
            reset();
        } else if (!strcmp(tok, "color")) {
            uint16_t c;
            int i = word(&p, arg, sizeof(arg), &q) ? name_of(arg, PAL_NAME, TUI_PAL_COUNT) : -1;
            if (i < 0) {
                why = "color: bg text dim accent selected danger green yellow blue";
            } else if (!word(&p, arg, sizeof(arg), &q) || !color_of(arg, &c)) {
                why = "color: RRGGBB, six hex digits";
            } else if (!skin()) {
                why = "no memory";
            } else {
                s_skin->pal[i] = muse_tui_pal[i] = c;
            }
        } else if (!strcmp(tok, "pet")) {
            uint16_t rows[16];
            int slot = word(&p, arg, sizeof(arg), &q) ? muse_tui_skin_slot(arg) : -1;
            if (slot < 0) {
                why = "pet: no such slot";
                break;
            }
            for (int r = 0; r < 16 && !why; r++) {
                if (!row_word(&p, arg, sizeof(arg))) {
                    why = "pet: 16 rows of 16 characters, or 64 hex digits";
                } else if (r == 0 && strlen(arg) == 64) {
                    for (int i = 0; i < 16 && !why; i++) {
                        int v = 0;
                        for (int d = 0; d < 4; d++) {
                            int h = hex_digit(arg[i * 4 + d]);
                            if (h < 0) {
                                why = "pet: 64 hex digits";
                            }
                            v = v << 4 | (h & 15);
                        }
                        rows[i] = (uint16_t)v;
                    }
                    break;
                } else if (strlen(arg) != 16) {
                    why = "pet: a row is 16 characters, '.' for off";
                } else {
                    rows[r] = 0;
                    for (int i = 0; i < 16; i++) {
                        rows[r] = (uint16_t)(rows[r] << 1 | (arg[i] != '.' && arg[i] != '_' && arg[i] != '0'));
                    }
                }
            }
            if (!why && !skin()) {
                why = "no memory";
            }
            if (!why) {
                memcpy(s_skin->frame[slot], rows, sizeof(rows));
                s_skin->changed[slot >> 3] |= (uint8_t)(1 << (slot & 7));
            }
        } else if (!strcmp(tok, "copy")) {
            /* copy FROM TO [TO...]: the same picture in other slots, to change a row or two of after. */
            int from = word(&p, arg, sizeof(arg), &q) ? muse_tui_skin_slot(arg) : -1, n = 0;
            if (from < 0) {
                why = "copy FROM TO [TO...]: no such slot";
            } else if (!skin()) {
                why = "no memory";
            }
            while (!why && word(&p, arg, sizeof(arg), &q)) {
                int to = muse_tui_skin_slot(arg);
                if (to < 0) {
                    why = "copy FROM TO [TO...]: no such slot";
                } else {
                    memmove(s_skin->frame[to], s_skin->frame[from], sizeof(s_skin->frame[to]));
                    s_skin->changed[to >> 3] |= (uint8_t)(1 << (to & 7));
                    n++;
                }
            }
            if (!why && !n) {
                why = "copy FROM TO [TO...]";
            }
        } else if (!strcmp(tok, "row")) {
            /* row SLOT N ROW: one row of a slot, 1 the top. */
            int slot = word(&p, arg, sizeof(arg), &q) ? muse_tui_skin_slot(arg) : -1;
            int r = slot >= 0 && word(&p, arg, sizeof(arg), &q) ? atoi(arg) : 0;
            if (slot < 0 || r < 1 || r > 16) {
                why = "row SLOT N ROW: a slot, then 1 (the top) to 16";
            } else if (!word(&p, arg, sizeof(arg), &q) || strlen(arg) != 16) {
                why = "row: 16 characters, '.' for off";
            } else if (!skin()) {
                why = "no memory";
            } else {
                uint16_t bits = 0;
                for (int i = 0; i < 16; i++) {
                    bits = (uint16_t)(bits << 1 | (arg[i] != '.' && arg[i] != '_' && arg[i] != '0'));
                }
                s_skin->frame[slot][r - 1] = bits;
                s_skin->changed[slot >> 3] |= (uint8_t)(1 << (slot & 7));
            }
        } else if (!strcmp(tok, "on") || !strcmp(tok, "off")) {
            bool on = tok[1] == 'n';
            int ev = word(&p, arg, sizeof(arg), &q) ? muse_tui_skin_event(arg) : -1;
            int a = on && ev >= 0 && word(&p, arg, sizeof(arg), &q) ? muse_tui_skin_slot(arg) : -1;
            if (ev < 0) {
                why = "event: wake call bye talk reply alarm notify charge low hour idle";
            } else if (on && a < 0) {
                why = "on EVENT SLOT [SLOT] [SECS] [COLOR] [\"LABEL\"]: no such slot";
            } else if (!skin()) {
                why = "no memory";
            } else if (!on) {
                s_skin->rule[ev].secs = 0;
                s_skin->label[ev][0] = '\0';
            } else {
                int b = a, secs = 3, i;
                uint16_t color = 0;
                char label[TUI_SKIN_LABEL_MAX] = "";
                while (!why && word(&p, arg, sizeof(arg), &q)) {
                    if (q) {
                        if (strlen(arg) >= sizeof(label)) {
                            why = "label: 21 bytes at most (7 CJK characters)";
                        } else {
                            strcpy(label, arg);
                        }
                    } else if ((i = muse_tui_skin_slot(arg)) >= 0) {
                        b = i;
                    } else if ((i = name_of(arg, PAL_NAME, TUI_PAL_COUNT)) >= 0) {
                        color = s_skin->pal[i];
                    } else if (color_of(arg, &color)) {
                    } else if (arg[0] >= '0' && arg[0] <= '9' && atoi(arg) >= 1 && atoi(arg) <= 30) {
                        secs = atoi(arg);
                    } else {
                        why = "on: a slot, 1-30 seconds, a colour or a \"label\"";
                    }
                }
                if (!why) {
                    s_skin->rule[ev].a = (uint8_t)a;
                    s_skin->rule[ev].b = (uint8_t)b;
                    s_skin->rule[ev].secs = (uint8_t)secs;
                    s_skin->rule[ev].color = color;
                    strcpy(s_skin->label[ev], label);
                }
            }
        } else {
            why = "statements: reset, color, pet, copy, row, on, off";
        }
        if (!why && word(&p, arg, sizeof(arg), &q)) {
            why = "more after the statement's end";
        }
    }
    s_version++;
    if (why && err) {
        snprintf(err, cap, "statement %d: %s", at, why);
    }
    return !why;
}

size_t muse_tui_skin_art(char *out, size_t cap, int slot)
{
    const uint16_t *rows = muse_tui_skin_frame(slot);
    size_t n = 0;
    for (int r = 0; r < 16 && n + 18 <= cap; r++) {
        for (int i = 0; i < 16; i++) {
            out[n++] = rows[r] & (0x8000 >> i) ? '#' : '.';
        }
        out[n++] = '\n';
    }
    if (cap) {
        out[n < cap ? n : cap - 1] = '\0';
    }
    return n;
}

size_t muse_tui_skin_missing(char *out, size_t cap);

#define PUT(...) do { \
        int put_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        n = put_ < 0 || (size_t)put_ >= cap - n ? cap - 1 : n + (size_t)put_; \
    } while (0)

size_t muse_tui_skin_describe(char *out, size_t cap, int slot)
{
    size_t n = 0;
    char hex[7];
    if (!cap) {
        return 0;
    }
    out[0] = '\0';
    const skin_t *k = s_skin;
    for (int i = 0; i < TUI_PAL_COUNT; i++) {
        if (muse_tui_pal[i] != PAL0[i]) {
            muse_tui_skin_hex(muse_tui_pal[i], hex);
            PUT("color %s %s\n", PAL_NAME[i], hex);
        }
    }
    for (int e = 0; k && e < TUI_EV_COUNT; e++) {
        if (!k->rule[e].secs) {
            continue;
        }
        PUT("on %s %s %s %d", EVENT_NAME[e], SLOT_NAME[k->rule[e].a % TUI_SKIN_SLOTS],
            SLOT_NAME[k->rule[e].b % TUI_SKIN_SLOTS], k->rule[e].secs);
        if (k->rule[e].color) {
            muse_tui_skin_hex(k->rule[e].color, hex);
            PUT(" %s", hex);
        }
        if (k->label[e][0]) {
            PUT(" \"%s\"", k->label[e]);
        }
        PUT("\n");
    }
    if (k && (k->changed[0] || k->changed[1])) {
        PUT("# redrawn:");
        for (int i = 0; i < TUI_SKIN_SLOTS; i++) {
            if (k->changed[i >> 3] & (1 << (i & 7))) {
                PUT(" %s", SLOT_NAME[i]);
            }
        }
        PUT("\n");
        n += muse_tui_skin_missing(out + n, cap - n);
    }
    if (slot >= 0 && slot < TUI_SKIN_SLOTS && cap - n > 17 * 16 + 16) {
        PUT("pet %s\n", SLOT_NAME[slot]);
        n += muse_tui_skin_art(out + n, cap - n, slot);
    }
    return n;
}

/* The states' slots that are still the built-in pet while others are redrawn, as a line to say so ("" if none). */
size_t muse_tui_skin_missing(char *out, size_t cap)
{
    size_t n = 0;
    const skin_t *k = s_skin;
    if (!cap) {
        return 0;
    }
    out[0] = '\0';
    if (!k || !(k->changed[0] || k->changed[1])) {
        return 0;
    }
    bool any = false;
    for (int i = 0; i < BUILT_IN; i++) {
        if (!(k->changed[i >> 3] & (1 << (i & 7)))) {
            if (!any) {
                PUT("# STILL THE OLD PET (shown in those states until redrawn):");
                any = true;
            }
            PUT(" %s", SLOT_NAME[i]);
        }
    }
    if (any) {
        PUT("\n");
    }
    return n;
}

#ifdef ESP_PLATFORM
#include "nvs.h"

#define NVS_SPACE "muse_tui"
#define NVS_KEY "skin"

void muse_tui_skin_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (!built_in_look()) {
        nvs_set_blob(h, NVS_KEY, s_skin, sizeof(*s_skin));
    } else {
        nvs_erase_key(h, NVS_KEY);
    }
    nvs_commit(h);
    nvs_close(h);
}

void muse_tui_skin_load(void)
{
    nvs_handle_t h;
    size_t n = 0;
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(h, NVS_KEY, NULL, &n) == ESP_OK && n == sizeof(skin_t) && skin()) {
        if (nvs_get_blob(h, NVS_KEY, s_skin, &n) == ESP_OK && s_skin->version == SKIN_VERSION) {
            memcpy(muse_tui_pal, s_skin->pal, sizeof(s_skin->pal));
            for (int e = 0; e < TUI_EV_COUNT; e++) {
                s_skin->label[e][TUI_SKIN_LABEL_MAX - 1] = '\0';
            }
            s_version++;
        } else {
            reset();
        }
    }
    nvs_close(h);
}
#else
void muse_tui_skin_save(void) {}
void muse_tui_skin_load(void) {}
#endif
