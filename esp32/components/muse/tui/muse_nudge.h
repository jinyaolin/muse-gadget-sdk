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
/* Alarms and the heartbeat (muse_nudge.c, CONFIG_MUSE_UI_TEXT). Any task unless a comment says otherwise. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUSE_ALARM_MAX 6
#define MUSE_ALARM_LABEL_MAX 64

typedef struct {
    int64_t at;                         /* unix seconds */
    uint8_t id;                         /* 1 to 250; 0: an empty place */
    bool daily;
    char label[MUSE_ALARM_LABEL_MAX];
} muse_alarm_t;

/* Loads what was kept and starts the task that watches the clock. Once. */
void muse_nudge_start(void);

/* An alarm at `at` (unix seconds, in the future), every day from then if daily. Its id, or -1: the clock isn't known
 * yet, the time has passed, or all MUSE_ALARM_MAX places are taken. */
int muse_alarm_set(int64_t at, bool daily, const char *label);
/* Forgets alarm id, or all of them (id < 0). False if there was none. */
bool muse_alarm_cancel(int id);
/* The alarms that are set, into out; how many. */
int muse_alarm_list(muse_alarm_t out[MUSE_ALARM_MAX]);
bool muse_alarm_any(void);
/* An alarm is ringing; its label into label. */
bool muse_alarm_ringing(char *label, size_t n);
/* Stops the ringing: any key does. False if nothing rang. */
bool muse_alarm_dismiss(void);

/* Lights the screen, beeps once and shows text as the caption (Muse's display.notify). */
void muse_nudge_notify(const char *text);

/* The heartbeat: how often the gadget asks Muse whether it has something for the owner, in minutes; 0: never. */
int muse_heartbeat_minutes(void);
void muse_heartbeat_set_minutes(int minutes);
/* One now, at the next quiet moment (the console's). */
void muse_heartbeat_now(void);

/* Powering off after this many minutes with nobody there (no key, no talk, nothing from Muse); 0: never. Off, the
 * gadget starts again by itself for an alarm and for the heartbeat. Not while a computer is on its USB. */
int muse_auto_off_minutes(void);
void muse_auto_off_set_minutes(int minutes);
/* The board's power-off, before it sleeps: sets the timer that starts it again (an alarm; the heartbeat too if the
 * power-off is this file's own). */
void muse_nudge_sleep_timer(void);

/* at as "YYYY-MM-DD HH:MM" in the gadget's time zone. */
void muse_nudge_time_text(time_t at, char *out, size_t n);

#ifdef __cplusplus
}
#endif
