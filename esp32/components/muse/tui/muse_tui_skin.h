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
 * The pet's look, which Muse may change (pet.script, pet.look): its frames, the screen's colours and what it does at
 * a few events. Nothing is held while the look is the built-in one; a changed one is one block of about 0.8 KB, kept
 * in NVS as it is.
 *
 * A script is statements, one a line (or after a ';'), each changing the look as it stands:
 *   reset                          the built-in look
 *   color NAME RRGGBB              bg text dim accent selected danger green yellow blue
 *   pet SLOT                       then 16 rows of 16 characters, '.' off and anything else on (or 64 hex digits)
 *   copy FROM TO [TO...]           a slot's picture into others
 *   row SLOT N ROW                 one row of a slot, 1 the top
 *   on EVENT SLOT [SLOT] [SECS] [NAME|RRGGBB] ["LABEL"]
 *   off EVENT
 * SLOT: idle blink listen1 listen2 think1 think2 speak1 speak2 error bye happy egg x1 x2 x3 x4.
 * EVENT: wake call bye talk reply alarm notify charge low hour idle.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    TUI_PAL_BG, TUI_PAL_TEXT, TUI_PAL_DIM, TUI_PAL_ACCENT, TUI_PAL_SELECTED, TUI_PAL_DANGER, TUI_PAL_GREEN,
    TUI_PAL_YELLOW, TUI_PAL_BLUE, TUI_PAL_COUNT,
};
/* The screen's colours, as the panel takes them. */
extern uint16_t muse_tui_pal[TUI_PAL_COUNT];

#define TUI_SKIN_SLOTS 16        /* the face's TUI_PET_COUNT frames, then x1 to x4 */
enum {
    TUI_EV_WAKE, TUI_EV_CALL, TUI_EV_BYE, TUI_EV_TALK, TUI_EV_REPLY, TUI_EV_ALARM, TUI_EV_NOTIFY, TUI_EV_CHARGE,
    TUI_EV_LOW, TUI_EV_HOUR, TUI_EV_IDLE, TUI_EV_COUNT,
};
#define TUI_SKIN_LABEL_MAX 22    /* 7 CJK characters */
typedef struct {
    uint8_t a, b;       /* the two slots it shows in turn */
    uint8_t secs;       /* 0: no rule */
    uint16_t color;     /* 0: the state's */
    const char *label;  /* "": the state's */
} muse_tui_react_t;

/* A slot's 16 rows, the MSB the left pixel. */
const uint16_t *muse_tui_skin_frame(int slot);
/* Runs a script on the look. False with why (and at which statement) in err; what ran before it stays. */
bool muse_tui_skin_apply(const char *script, char *err, size_t cap);
/* Counts every change to the look: what is drawn of it is stale. */
uint32_t muse_tui_skin_version(void);
/* What the look does at an event; false: nothing. */
bool muse_tui_skin_rule(int event, muse_tui_react_t *out);
/* The slot or event of this name, or -1. */
int muse_tui_skin_slot(const char *name);
int muse_tui_skin_event(const char *name);
const char *muse_tui_skin_slot_name(int slot);
/* The look as a script that makes it from the built-in one, without the frames (a slot >= 0: with that one). Returns
 * what it wrote, less than cap. */
size_t muse_tui_skin_describe(char *out, size_t cap, int slot);
/* The states' slots still the built-in pet while others are redrawn, as a "# ..." line; "" if none. */
size_t muse_tui_skin_missing(char *out, size_t cap);
/* A slot's 16 rows as text, a newline after each. */
size_t muse_tui_skin_art(char *out, size_t cap, int slot);
/* RRGGBB of a panel colour. */
void muse_tui_skin_hex(uint16_t color, char out[7]);
/* The look kept in NVS, at boot; and keeping it. */
void muse_tui_skin_load(void);
void muse_tui_skin_save(void);

#ifdef __cplusplus
}
#endif
