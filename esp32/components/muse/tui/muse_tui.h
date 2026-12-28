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
/*
 * Muse in text mode (CONFIG_MUSE_UI_TEXT): the muse_ui.h API with no LVGL. Lines of 16 px bitmap text, a 1-bit pet
 * and the button menu go straight to the panel through esp_lcd, a strip of a few rows at a time, so the UI's RAM is
 * one strip and its task's stack. A board supplies its panel (muse_tui_board_panel) in place of display_start, and
 * points display_pause at muse_tui_display_pause.
 */
#include <stdbool.h>

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The board's: its panel, initialised and on, the backlight's PWM ready at 0, and the panel's IO for the UI's
 * transfer-done callback. NULL if it couldn't. */
esp_lcd_panel_handle_t muse_tui_board_panel(esp_lcd_panel_io_handle_t *io);

/* muse_board_t.display_pause: no drawing while the chip naps. */
void muse_tui_display_pause(bool pause);

/* The owner's choice in the menu: a call started by two quick presses is hands-free, not hold-to-talk. Any task. */
bool muse_tui_call_handsfree(void);
/* The menu or its review page covers the face (muse_tui_menu.c). */
bool muse_tui_menu_showing(void);

/* The note on the face's bottom line, from any task: Muse's (display.info) or the console's. It stays ttl_s seconds
 * (0: until the next one or a restart); "" takes it away, and the clock shows there again. Longer than the line, it
 * runs across. At most MUSE_TUI_INFO_MAX - 1 bytes are kept. */
/* What the face shows now, as text (the pet's pixels, the lines' words, the colours), for Muse, which can't see it.
 * 0 while the face isn't drawn: the screen is dark or the menu covers it. Any task but the UI's; waits up to 0.8 s. */
size_t muse_tui_look(char *out, size_t cap);
/* The pet answers this event (TUI_EV_ in tui/muse_tui_skin.h) now, as the look's script has it. */
void muse_tui_play(int event);

#define MUSE_TUI_INFO_MAX 161
void muse_tui_set_info(const char *text, int ttl_s);

#ifdef __cplusplus
}
#endif
