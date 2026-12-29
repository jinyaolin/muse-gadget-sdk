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

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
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

static int64_t s_beat_next_us;   /* when the next heartbeat goes (0: none is due) */
#define next_us s_beat_next_us

static void heartbeat_tick(int64_t now_us)
{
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

#undef next_us

/* ─── Powering off when nobody is there ─────────────────────────────────── */

/*
 * Left on, the gadget ran its cell flat in a night: its screen dark and Wi-Fi off, the chip and the amp still draw
 * some 30 mA. So after s_off_min minutes of nothing (no key, no talk, nothing from Muse) it powers off, which on
 * this board is deep sleep until a key. It sets a timer first, for the next alarm (a little early: the sleeping
 * clock drifts) and the next heartbeat, and the start that timer makes is a short one: the heartbeat goes, Muse has
 * QUICK_S to answer it with a note, and the gadget powers off again unless somebody came.
 */
#define QUICK_S 90                  /* a start made by the timer, nobody there: on for this long after the last sign of life */
#define QUICK_MAX_S 240             /* ...and no longer than this for a heartbeat that can't go (no network) */
#define ALARM_NEAR_S (20 * 60)      /* an alarm this near: stay on for it */
static uint8_t s_off_min = 30;
static bool s_quick;                /* this start was the timer's and nobody has talked to it since */
static bool s_auto_off;             /* the power-off under way is this file's */
static RTC_DATA_ATTR uint8_t s_woke_for_beat;   /* through deep sleep: the timer set was the heartbeat's */

int muse_auto_off_minutes(void)
{
    return s_off_min;
}

void muse_auto_off_set_minutes(int minutes)
{
    s_off_min = (uint8_t)(minutes < 0 ? 0 : minutes > 240 ? 240 : minutes);
    nvs_handle_t h;
    if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "off_min", s_off_min);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "auto power-off after %d min", s_off_min);
}

/* Seconds to the next alarm; -1: none, or the clock isn't known. */
static long next_alarm_s(void)
{
    time_t now;
    long best = -1;
    if (!clock_known(&now)) {
        return -1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < MUSE_ALARM_MAX; i++) {
        const muse_alarm_t *a = &s_store.alarm[i];
        if (a->id) {
            long in = a->at > now ? (long)(a->at - now) : 0;
            best = best < 0 || in < best ? in : best;
        }
    }
    xSemaphoreGive(s_lock);
    return best;
}

/* The board's power-off, about to sleep: the timer that ends it. A person's power-off wakes for an alarm only. */
void muse_nudge_sleep_timer(void)
{
    if (!s_lock) {
        return;
    }
    long alarm_s = next_alarm_s();
    int64_t wake_us = -1;
    s_woke_for_beat = 0;
    if (alarm_s >= 0) {
        long early = alarm_s / 50 + 15;   /* 2% and a start's time */
        early = early > 900 ? 900 : early;
        wake_us = (alarm_s > early ? alarm_s - early : 1) * 1000000LL;
    }
    if (s_auto_off && s_store.beat_min) {
        int64_t beat_us = s_beat_next_us ? s_beat_next_us - esp_timer_get_time() : s_store.beat_min * 60000000LL;
        beat_us = beat_us < 5000000 ? 5000000 : beat_us;
        if (wake_us < 0 || beat_us < wake_us) {
            wake_us = beat_us;
            s_woke_for_beat = 1;
        }
    }
    if (wake_us > 0) {
        ESP_LOGI(TAG, "off: the timer starts it again in %lld s, for %s", (long long)(wake_us / 1000000),
                 s_woke_for_beat ? "the heartbeat" : "an alarm");
        esp_sleep_enable_timer_wakeup((uint64_t)wake_us);
    }
}

/* Bench (the console's off=SECS): powers off now as if nobody had been there, a computer on the USB or not, the
 * heartbeat's timer SECS from now (0: where it is). */
static atomic_int s_bench_off = -1;
static RTC_DATA_ATTR uint8_t s_bench_no_host;   /* through its sleeps: the bench's computer doesn't keep it on */
void muse_auto_off_bench(int beat_s)
{
    atomic_store(&s_bench_off, beat_s);
}

static void auto_off_tick(void)
{
    static int64_t quick_from_us, off_at_us;
    int bench = atomic_exchange(&s_bench_off, -1);
    if (bench >= 0) {
        if (bench > 0) {
            s_beat_next_us = esp_timer_get_time() + bench * 1000000LL;
        }
        ESP_LOGI(TAG, "bench: powering off (heartbeat every %d min, auto-off after %d min)", s_store.beat_min, s_off_min);
        s_auto_off = true;
        s_bench_no_host = 1;
        off_at_us = esp_timer_get_time();
        muse_input_request_power_off();
        return;
    }
    if (s_auto_off && esp_timer_get_time() - off_at_us > 30000000) {
        s_auto_off = false;   /* it didn't go (the board refused): as before */
    }
    if (!s_off_min || s_auto_off) {
        return;
    }
    /* (not muse_voice_resting(): that is the screen dark as well, and a start's screen is lit for a while) */
    bool quiet = !atomic_load(&s_ring) && !muse_voice_in_call() && muse_state_mode(NULL) == MUSE_MODE_IDLE;
    if (s_quick && !quiet && !atomic_load(&s_ring)) {
        s_quick = false;   /* somebody talks to it: an ordinary start from here */
    }
    extern bool muse_console_host(void);
    extern bool muse_tui_menu_showing(void);
    long alarm_s = next_alarm_s();
    if (!quiet || (muse_console_host() && !s_bench_no_host) || muse_tui_menu_showing() || (alarm_s >= 0 && alarm_s < ALARM_NEAR_S)) {
        return;
    }
    float idle = muse_state_idle_secs();
    bool off;
    if (s_quick) {
        if (!quick_from_us) {
            quick_from_us = esp_timer_get_time();
        }
        bool stuck = esp_timer_get_time() - quick_from_us > QUICK_MAX_S * 1000000LL;
        off = stuck || (!atomic_load(&s_beat_now) && idle > QUICK_S);
    } else {
        off = idle > s_off_min * 60.0f;
    }
    if (off) {
        ESP_LOGI(TAG, "nobody for %d s: powering off", (int)idle);
        s_auto_off = true;
        off_at_us = esp_timer_get_time();
        muse_input_request_power_off();
    }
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
            auto_off_tick();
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
        nvs_get_u8(h, "off_min", &s_off_min);
        nvs_close(h);
    }
    if (esp_sleep_get_wakeup_causes() & BIT(ESP_SLEEP_WAKEUP_TIMER)) {
        s_quick = true;
        if (s_woke_for_beat && s_store.beat_min) {
            atomic_store(&s_beat_now, true);
        }
        ESP_LOGI(TAG, "started by the timer, for %s", s_woke_for_beat ? "the heartbeat" : "an alarm");
        /* Counted where the next start can read it: a computer that opens the USB port to look resets the chip. */
        if (nvs_open(NVS_SPACE, NVS_READWRITE, &h) == ESP_OK) {
            uint32_t starts = 0;
            nvs_get_u32(h, "tstarts", &starts);
            nvs_set_u32(h, "tstarts", starts + 1);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    if (nvs_open(NVS_SPACE, NVS_READONLY, &h) == ESP_OK) {
        uint32_t starts = 0;
        nvs_get_u32(h, "tstarts", &starts);
        nvs_close(h);
        ESP_LOGI(TAG, "auto power-off after %d min; the timer has started this gadget %u times", s_off_min,
                 (unsigned)starts);
    }
    s_woke_for_beat = 0;
    xTaskCreate(nudge_task, "muse_nudge", 3584, NULL, 3, NULL);
}
