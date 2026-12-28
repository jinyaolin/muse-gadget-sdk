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
 * What the gadget does by the clock (CONFIG_MUSE_UI_TEXT): alarms Muse sets, which ring when their time comes, and
 * a heartbeat the owner turns on in the menu, which asks Muse every so often whether it has anything to tell them.
 *
 * - Alarms are kept in NVS and need the clock (the text UI starts SNTP): none rings until the time is known, and one
 *   that came due while the gadget was off rings once it is on again, if less than an hour late.
 * - A heartbeat is a typed message to Muse, sent and not waited on: Muse answers, if it has something, with this
 *   gadget's own commands (display.notify, display.info, alarm.set).
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "muse_chat.h"
#include "muse_input.h"
#include "muse_nudge.h"
#include "muse_state.h"
#include "muse_voice.h"

static const char *TAG = "muse_nudge";

#define NVS_SPACE "muse_nudge"
#define RING_S 60                   /* an alarm nobody stops */
#define LATE_S 3600                 /* one this late is dropped unrung */
#define CLOCK_KNOWN 1700000000      /* a time before this was never set */

typedef struct {
    uint8_t version;
    uint8_t beat_min;               /* 0: no heartbeat */
    uint8_t next_id;
    muse_alarm_t alarm[MUSE_ALARM_MAX];
} store_t;

static store_t s_store = { .version = 1, .next_id = 1 };
static SemaphoreHandle_t s_lock;
static char s_ringing[MUSE_ALARM_LABEL_MAX];
static atomic_bool s_ring;
static int64_t s_ring_until_us;
static atomic_bool s_beat_now;

static void save_locked(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "store", &s_store, sizeof(s_store));
        nvs_commit(h);
        nvs_close(h);
    }
}

static bool clock_known(time_t *now)
{
    *now = time(NULL);
    return *now > CLOCK_KNOWN;
}

void muse_nudge_time_text(time_t at, char *out, size_t n)
{
    struct tm tm;
    localtime_r(&at, &tm);
    char text[80];
    snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min);
    strlcpy(out, text, n);
}

/* ─── Alarms ────────────────────────────────────────────────────────────── */

int muse_alarm_set(int64_t at, bool daily, const char *label)
{
    time_t now;
    if (!clock_known(&now) || at <= now) {
        return -1;
    }
    int id = -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MUSE_ALARM_MAX; i++) {
        muse_alarm_t *a = &s_store.alarm[i];
        if (!a->id) {
            memset(a, 0, sizeof(*a));
            a->id = s_store.next_id;
            s_store.next_id = (uint8_t)(s_store.next_id % 250 + 1);
            a->at = at;
            a->daily = daily;
            strlcpy(a->label, label ? label : "", sizeof(a->label));
            id = a->id;
            save_locked();
            break;
        }
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "alarm %d set, %lld s from now%s", id, (long long)(at - now), daily ? ", daily" : "");
    return id;
}

bool muse_alarm_cancel(int id)
{
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MUSE_ALARM_MAX; i++) {
        if (s_store.alarm[i].id && (id < 0 || s_store.alarm[i].id == id)) {
            s_store.alarm[i].id = 0;
            found = true;
        }
    }
    if (found) {
        save_locked();
    }
    xSemaphoreGive(s_lock);
    return found;
}

int muse_alarm_list(muse_alarm_t out[MUSE_ALARM_MAX])
{
    int n = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MUSE_ALARM_MAX; i++) {
        if (s_store.alarm[i].id) {
            out[n++] = s_store.alarm[i];
        }
    }
    xSemaphoreGive(s_lock);
    return n;
}

bool muse_alarm_any(void)
{
    muse_alarm_t all[MUSE_ALARM_MAX];
    return s_lock && muse_alarm_list(all) > 0;
}

bool muse_alarm_ringing(char *label, size_t n)
{
    if (!atomic_load(&s_ring)) {
        return false;
    }
    if (label && n) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        strlcpy(label, s_ringing, n);
        xSemaphoreGive(s_lock);
    }
    return true;
}

bool muse_alarm_dismiss(void)
{
    if (!atomic_exchange(&s_ring, false)) {
        return false;
    }
    ESP_LOGI(TAG, "alarm stopped");
    return true;
}

/* The alarms that came due: each rings (the last one's label shows), and goes, or moves on a day. */
static void alarms_tick(void)
{
    time_t now;
    if (!clock_known(&now)) {
        return;
    }
    bool due = false, changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MUSE_ALARM_MAX; i++) {
        muse_alarm_t *a = &s_store.alarm[i];
        if (!a->id || a->at > now) {
            continue;
        }
        if (now - a->at <= LATE_S) {
            due = true;
            strlcpy(s_ringing, a->label, sizeof(s_ringing));
        }
        if (a->daily) {
            while (a->at <= now) {
                a->at += 86400;
            }
        } else {
            a->id = 0;
        }
        changed = true;
    }
    if (changed) {
        save_locked();
    }
    xSemaphoreGive(s_lock);
    if (due) {
        ESP_LOGI(TAG, "alarm rings");
        s_ring_until_us = esp_timer_get_time() + RING_S * 1000000LL;
        atomic_store(&s_ring, true);
        muse_input_wake("alarm");
    }
}

/* Three chirps a second while it rings, the voice task's own chirp (none while Muse has the speaker: the screen
 * still says so). */
static void ring_tick(int tenth)
{
    if (!atomic_load(&s_ring)) {
        return;
    }
    if (esp_timer_get_time() > s_ring_until_us) {
        muse_alarm_dismiss();
        return;
    }
    if (tenth % 10 == 0 || tenth % 10 == 2 || tenth % 10 == 4) {
        muse_voice_request_chirp();
    }
    if (tenth % 50 == 0) {
        muse_input_wake("alarm");   /* the screen stays lit while it rings */
    }
}

static uint32_t s_notifies;
uint32_t muse_nudge_notifies(void)
{
    return s_notifies;
}

void muse_nudge_notify(const char *text)
{
    s_notifies++;
    muse_input_wake("notify");
    muse_state_set_caption(text);
    muse_voice_request_chirp();
}

/* ─── The heartbeat ─────────────────────────────────────────────────────── */

int muse_heartbeat_minutes(void)
{
    return s_store.beat_min;
}

void muse_heartbeat_set_minutes(int minutes)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_store.beat_min = (uint8_t)(minutes < 0 ? 0 : minutes > 240 ? 240 : minutes);
    save_locked();
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "heartbeat every %d min", s_store.beat_min);
}

void muse_heartbeat_now(void)
{
    atomic_store(&s_beat_now, true);
}

static void heartbeat_tick(int64_t now_us)
{
    static int64_t next_us;
    int minutes = s_store.beat_min;
    bool forced = atomic_load(&s_beat_now);
    if (!minutes && !forced) {
        next_us = 0;
        return;
    }
    if (!next_us) {
        next_us = now_us + minutes * 60000000LL;   /* the first one an interval after it is turned on, or after boot */
    }
    if (!forced && now_us < next_us) {
        return;
    }
    /* Not over a talk or a call, nor before Muse is in reach: it waits for the next quiet moment. */
    if (muse_voice_in_call() || muse_state_mode(NULL) != MUSE_MODE_IDLE || !muse_chat_ready()) {
        return;
    }
    atomic_store(&s_beat_now, false);
    next_us = now_us + (minutes ? minutes : 60) * 60000000LL;
    char when[24] = "unknown";
    static char text[640];   /* the task's only */
    time_t now;
    if (clock_known(&now)) {
        muse_nudge_time_text(now, when, sizeof(when));
    }
    snprintf(text, sizeof(text),
             "[Gadget heartbeat, not the owner speaking] This gadget checks in on a timer the owner turned on. Its "
             "local time is %s. If there is something the owner should know now (an event coming up, a reminder, "
             "something that changed), tell them through this gadget's commands: display.notify lights the screen "
             "and beeps, display.info keeps a line at the bottom of its screen, alarm.set rings later. If there is "
             "nothing, do nothing and keep any reply to one word: it is not shown.", when);
    bool sent = muse_chat_send_text(text);
    ESP_LOGI(TAG, "heartbeat %s", sent ? "sent" : "not sent");
}

static void nudge_task(void *arg)
{
    (void)arg;
    for (int tenth = 0;; tenth++) {
        vTaskDelay(pdMS_TO_TICKS(100));
        ring_tick(tenth);
        if (tenth % 10 == 0) {
            alarms_tick();
            heartbeat_tick(esp_timer_get_time());
        }
    }
}

void muse_nudge_start(void)
{
    if (s_lock) {
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) == ESP_OK) {
        store_t stored;
        size_t n = sizeof(stored);
        if (nvs_get_blob(h, "store", &stored, &n) == ESP_OK && n == sizeof(stored) && stored.version == 1) {
            s_store = stored;
        }
        nvs_close(h);
    }
    xTaskCreate(nudge_task, "muse_nudge", 3584, NULL, 3, NULL);
}
