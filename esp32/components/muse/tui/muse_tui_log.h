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
 * The text UI's talk so far (CONFIG_MUSE_UI_TEXT): what was heard and what Muse said, newest last, in a fixed
 * 2 KB of RAM, the oldest going as it fills. The menu's review page reads it back (tui/muse_tui_menu.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Adds text from any task: 'U' the user's words, 'M' Muse's. more: it goes on the end of the last entry if that
 * is also who's (a reply that comes a page at a time). */
void muse_tui_log_add(char who, const char *text, bool more);
/* Changes with every add. */
uint32_t muse_tui_log_version(void);
/* The log as lines w pixels wide: where each starts, into at (the newest max of them); the count. */
int muse_tui_log_lines(uint16_t *at, int max, int w);
/* The line at a place muse_tui_log_lines gave, into out; whose it is ('U' or 'M'), 0 if the log changed since
 * (version isn't its). */
char muse_tui_log_line(uint32_t version, uint16_t at, int w, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
