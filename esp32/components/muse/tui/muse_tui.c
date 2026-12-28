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
 * Muse's face in text mode: the muse_ui.h API for boards with CONFIG_MUSE_UI_TEXT, in place of muse_ui.c. What the
 * LVGL face says, as an early virtual pet's screen would: a bar of status icons, a 16 x 16 pet, a line for what is
 * going on (nothing when all is well), three lines of caption and a line of note: Muse's, or the time. This file gathers what to
 * show and owns the panel; muse_tui_draw.c draws it.
 *
 * - Nothing is kept of the screen but a hash per line: a line is drawn again, whole, when what it shows changes. Each
 *   goes to the panel a TUI_BAND_ROWS strip at a time from the one strip buffer, and waits for its transfer.
 * - Link's setup prompt and a pairing code take the caption's lines. The prompt arms once its lines are on the panel.
 * - Asleep, the backlight is off and the panel sleeps; nothing is drawn until it wakes, then everything is.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_clock.h"
#include "muse_console.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_mem.h"
#include "muse_menu.h"
#include "muse_nudge.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_tui.h"
#include "muse_tui_priv.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_tui";

#define TICK_MS 100
#define CALL_TICK_MS 250            /* in a call the CPU is the call's: the face looks less often */
#define PET_FRAME_MS 500
#define UI_STACK 4096

static esp_lcd_panel_handle_t s_panel;
static SemaphoreHandle_t s_sent;
static TaskHandle_t s_task;
static atomic_bool s_paused, s_dark;
static atomic_int s_preview_brightness = -1, s_volume_hint;
static int s_brightness = -1;

/* ─── The panel ─────────────────────────────────────────────────────────── */

static bool on_sent(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *data, void *ctx)
{
    (void)io;
    (void)data;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_sent, &woken);
    return woken == pdTRUE;
}

/* The strip's first rows rows to the panel at y, and wait until they're there (the strip is then free again). */
void muse_tui_band_send(int y, int rows)
{
    xSemaphoreTake(s_sent, 0);
    if (esp_lcd_panel_draw_bitmap(s_panel, 0, y, TUI_W, y + rows, muse_tui_band) == ESP_OK) {
        xSemaphoreTake(s_sent, pdMS_TO_TICKS(200));
    }
}

/* ─── The face ──────────────────────────────────────────────────────────── */

static int pet_frame(muse_mode_t mode, muse_voice_view_t view, bool online, int64_t now_us)
{
    int beat = (int)(now_us / (PET_FRAME_MS * 1000));
    if (view == MUSE_VOICE_VIEW_CONNECTING) {
        return TUI_PET_EGG;
    }
    if (view == MUSE_VOICE_VIEW_LISTENING) {
        mode = MUSE_MODE_LISTENING;
    } else if (view == MUSE_VOICE_VIEW_THINKING || view == MUSE_VOICE_VIEW_WORKING) {
        mode = MUSE_MODE_THINKING;
    } else if (view == MUSE_VOICE_VIEW_SPEAKING) {
        mode = MUSE_MODE_SPEAKING;
    } else if (view == MUSE_VOICE_VIEW_READY) {
        mode = MUSE_MODE_IDLE;
    }
    switch (mode) {
    case MUSE_MODE_BOOT: return TUI_PET_EGG;
    case MUSE_MODE_LISTENING: return beat & 1 ? TUI_PET_LISTEN_B : TUI_PET_LISTEN_A;
    case MUSE_MODE_THINKING: return beat & 2 ? TUI_PET_THINK_B : TUI_PET_THINK_A;
    case MUSE_MODE_SPEAKING: return beat & 1 ? TUI_PET_SPEAK_B : TUI_PET_SPEAK_A;
    case MUSE_MODE_ERROR: return TUI_PET_ERROR;
    case MUSE_MODE_OFF: return TUI_PET_BYE;
    default:
        if (!online) {
            return TUI_PET_BYE;   /* dozing: nobody to talk to */
        }
        if (muse_state_happiness() > 0.05f) {
            return TUI_PET_HAPPY;
        }
        return beat % 8 == 7 ? TUI_PET_BLINK : TUI_PET_IDLE;
    }
}

/* Idle and well, the pet says it and there are no words; else what is the matter. */
static const char *idle_label(muse_wifi_state_t wifi)
{
    static bool joined;   /* since boot: from then on, a drop is reconnecting */
    switch (wifi) {
    case MUSE_WIFI_CONNECTED:
        joined = true;
        return "";
    case MUSE_WIFI_OFF: return TUI_T("Wi-Fi off", "Wi-Fi 已關閉");
    case MUSE_WIFI_NO_NETWORK: return TUI_T("Set up Wi-Fi", "請設定 Wi-Fi");
    case MUSE_WIFI_NOT_NEARBY: return TUI_T("No Wi-Fi", "找不到 Wi-Fi");
    default: return joined ? TUI_T("Reconnecting", "重新連線中") : TUI_T("Connecting", "連線中");
    }
}

static const char *mode_label(muse_mode_t mode, int64_t now_us)
{
    static const char *const DOTS[] = { ".", ". .", ". . ." };
    switch (mode) {
    case MUSE_MODE_BOOT: return TUI_T("Waking up", "啟動中");
    case MUSE_MODE_THINKING: return DOTS[(now_us / 400000) % 3];
    case MUSE_MODE_ERROR: return TUI_T("Something went wrong", "發生錯誤");
    case MUSE_MODE_OFF: return TUI_T("Goodbye", "再見");
    default: return "";   /* listening has the meter, speaking the pet's mouth and the caption */
    }
}

static uint16_t mode_color(muse_mode_t mode)
{
    switch (mode) {
    case MUSE_MODE_LISTENING: return TUI_GREEN;
    case MUSE_MODE_THINKING: return TUI_YELLOW;
    case MUSE_MODE_SPEAKING: return TUI_BLUE;
    case MUSE_MODE_ERROR: return TUI_DANGER;
    case MUSE_MODE_BOOT:
    case MUSE_MODE_OFF: return TUI_DIM;
    default: return TUI_ACCENT;
    }
}

/* ─── The look's events, and the screen as text (muse_tui_skin.h) ───────── */

static int s_react = -1;            /* the event the pet is answering */
static int64_t s_react_until_us;
static atomic_int s_play = -1;      /* an event asked for from outside (pet.look's play) */
static _Atomic(char *) s_look_out;  /* where a look is wanted, s_look_cap bytes of it */
static size_t s_look_cap;
static atomic_bool s_look_done;
static TaskHandle_t s_look_task;

static void react(int event, int64_t now_us)
{
    muse_tui_react_t r;
    if (muse_tui_skin_rule(event, &r)) {
        s_react = event;
        s_react_until_us = now_us + r.secs * 1000000LL;
    }
}

void muse_tui_play(int event)
{
    atomic_store(&s_play, event);
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

/* What the face shows, in words, for whoever can't see it. */
static void look_write(char *out, size_t cap, const muse_tui_face_t *f)
{
    char hex[7];
    size_t n = 0;
#define PUT(...) do { \
        int put_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        n = put_ < 0 || (size_t)put_ >= cap - n ? cap - 1 : n + (size_t)put_; \
    } while (0)
    PUT("status bar: wifi %d/4%s%s", f->wifi_bars < 0 ? 0 : f->wifi_bars, f->ble ? ", phone setup" : "",
        f->alarm ? ", alarm set" : "");
    if (f->call_secs >= 0) {
        PUT(", call %d:%02d", f->call_secs / 60, f->call_secs % 60);
    }
    if (f->battery_pct >= 0) {
        PUT(", battery %d%%%s", f->battery_pct, f->charging ? " charging" : "");
    }
    muse_tui_skin_hex(f->color, hex);
    PUT("\npet: slot %s, colour %s%s, 16x16 drawn 7x\n", muse_tui_skin_slot_name(f->pet), hex,
        f->bob ? ", raised" : "");
    if (cap - n > 17 * 16 + 1) {
        n += muse_tui_skin_art(out + n, cap - n, f->pet);
    }
    if (f->meter >= 0) {
        PUT("under the pet: a level meter, %d of %d lit\n", f->meter, TUI_METER_MAX);
    } else {
        PUT("under the pet: \"%s\"\n", f->label ? f->label : "");
    }
    if (f->card[0]) {
        PUT("card: \"%s\" / \"%s\" / \"%s\"\n", f->card[0], f->card[1] ? f->card[1] : "",
            f->card[2] ? f->card[2] : "");
    } else {
        PUT("caption (3 lines): \"%.120s\"\n", f->caption ? f->caption : "");
    }
    PUT("bottom line: \"%.80s\"%s", f->info ? f->info : "", f->info_dim ? " (dim)" : "");
#undef PUT
}

size_t muse_tui_look(char *out, size_t cap)
{
    if (!s_task || cap < 64) {
        return 0;
    }
    out[0] = '\0';
    s_look_cap = cap;
    s_look_task = xTaskGetCurrentTaskHandle();
    atomic_store(&s_look_done, false);
    atomic_store(&s_look_out, out);
    xTaskNotifyGive(s_task);
    for (int i = 0; i < 8 && !atomic_load(&s_look_done); i++) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
    }
    if (atomic_exchange(&s_look_out, NULL)) {
        return 0;   /* the face isn't being drawn (the screen is dark, or the menu covers it) */
    }
    while (!atomic_load(&s_look_done)) {
        vTaskDelay(1);   /* it was taken: it is being written */
    }
    return strlen(out);
}

static bool s_card;             /* the caption's lines show the pairing card */
static bool s_prompt_up;        /* and it is Link's setup prompt, on the panel */
static int64_t s_volume_until_us;
static int s_volume_shown;

static void prompt_gone(void)
{
    if (s_prompt_up) {
        s_prompt_up = false;
        muse_link_prompt_hidden();
    }
}

/* The firmware's own captions the face has another way of saying (the state line, the pet) or says in the UI's
 * language; anything else, Muse's words above all, as it is. */
static const char *caption_local(const char *caption)
{
    static const struct { const char *from, *to; } MAP[] = {
        { "Connecting to Muse...", "" },
        { "In a call, press to hang up", "" },
        { "Hold OK to talk", "" },
        { "Hanging up...", "" },
        { "One moment...", "" },
        { "CALL ENDED", TUI_T("Call ended", "通話結束") },
        { "CALL ENDED: ALL QUIET", TUI_T("Call ended: all quiet", "太久沒說話，通話結束") },
        { "CALL TIME LIMIT", TUI_T("Call ended: time limit", "通話時間到，已結束") },
        { "MUSE DIDN'T ANSWER", TUI_T("Muse didn't answer", "Muse 沒有接聽") },
        { "Hold to talk", TUI_T("Hold OK to talk", "按住 OK 說話") },
    };
    for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
        if (!strcmp(caption, MAP[i].from)) {
            return MAP[i].to;
        }
    }
    return caption;
}

/* ─── The bottom line: Muse's note, or the time ─────────────────────────── */

#define TICKER_STEP 4               /* pixels a tick */
static portMUX_TYPE s_info_mux = portMUX_INITIALIZER_UNLOCKED;
static char s_info[MUSE_TUI_INFO_MAX];
static int64_t s_info_until_us;     /* 0: no end */
static uint32_t s_info_version;

void muse_tui_set_info(const char *text, int ttl_s)
{
    char buf[MUSE_TUI_INFO_MAX];
    size_t n = 0;
    /* One line: whole UTF-8 characters that fit, a line break or a tab as a space. */
    for (const char *p = text ? text : ""; *p;) {
        const char *at = p;
        uint32_t cp = muse_tui_utf8_next(&p);
        if ((size_t)(p - at) + n >= sizeof(buf)) {
            break;
        }
        if (cp < 0x20) {
            buf[n++] = ' ';
        } else {
            memcpy(buf + n, at, (size_t)(p - at));
            n += (size_t)(p - at);
        }
    }
    buf[n] = '\0';
    int64_t until = ttl_s > 0 ? esp_timer_get_time() + ttl_s * 1000000LL : 0;
    portENTER_CRITICAL(&s_info_mux);
    memcpy(s_info, buf, n + 1);
    s_info_until_us = until;
    s_info_version++;
    portEXIT_CRITICAL(&s_info_mux);
    ESP_LOGI(TAG, "info: %u bytes, %d s", (unsigned)n, ttl_s);
}

/* The note as it is now into out (MUSE_TUI_INFO_MAX), "" once its time is up; *x back to 0 when it changed. */
static void info_take(char *out, uint32_t *version, int *x, int64_t now_us)
{
    portENTER_CRITICAL(&s_info_mux);
    if (s_info_until_us && now_us > s_info_until_us) {
        s_info[0] = '\0';
        s_info_until_us = 0;
        s_info_version++;
    }
    if (*version != s_info_version) {
        *version = s_info_version;
        memcpy(out, s_info, sizeof(s_info));
        *x = 0;
    }
    portEXIT_CRITICAL(&s_info_mux);
}

/* The date, the weekday and the time, once the clock is known: the phone's (muse_clock.h), else the network's in
 * CONFIG_MUSE_UI_TEXT_TZ. "" until then. */
static void clock_text(char *out, size_t n)
{
    static const char *const DAY[7] = {
        TUI_T("Sun", "週日"), TUI_T("Mon", "週一"), TUI_T("Tue", "週二"), TUI_T("Wed", "週三"),
        TUI_T("Thu", "週四"), TUI_T("Fri", "週五"), TUI_T("Sat", "週六"),
    };
    struct tm tm;
    out[0] = '\0';
    if (!muse_clock_local(&tm)) {
        time_t now = time(NULL);
        if (now < 1700000000) {
            return;   /* never set */
        }
        localtime_r(&now, &tm);
    }
    snprintf(out, n, "%d/%d %s %d:%02d", tm.tm_mon + 1, tm.tm_mday, DAY[tm.tm_wday % 7], tm.tm_hour, tm.tm_min);
}

/* The network's time, asked for once Wi-Fi is up, unless something else already runs the client. */
static void clock_start(bool online)
{
    static bool started;
    if (started || !online) {
        return;
    }
    started = true;
    setenv("TZ", CONFIG_MUSE_UI_TEXT_TZ, 1);
    tzset();
    if (!esp_sntp_enabled()) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
        if (esp_netif_sntp_init(&config) != ESP_OK) {
            ESP_LOGW(TAG, "no network time: the bottom line has no clock");
        }
    }
}

static void face_tick(int64_t now_us)
{
    /* The UI task's only: off its stack. */
    static muse_wifi_status_t w;
    static muse_ble_status_t b;
    static muse_chat_status_t h;
    static char caption[MUSE_CAPTION_MAX];
    static uint32_t caption_version, presence_version;
    static char presence_text[MUSE_PRESENCE_TEXT_MAX];
    static muse_presence_t presence;
    static int64_t call_since_us;
    static char label[48], code[12];

    muse_mode_t mode = muse_state_mode(NULL);
    bool call = muse_voice_in_call();
    muse_voice_view_t view = call ? muse_voice_call_view() : MUSE_VOICE_VIEW_NONE;
    muse_wifi_status(&w);
    muse_ble_status(&b);
    muse_chat_status(&h);
    muse_power_t p = muse_state_power();
    bool paired = h.state != MUSE_CHAT_NOT_SET;
    bool online = w.state == MUSE_WIFI_CONNECTED;
    clock_start(online);
    if (!call) {
        call_since_us = 0;
    } else if (!call_since_us) {
        call_since_us = now_us;
    }
    /* In a call the call's view is the state: what the meter, the dots and the colour go by. */
    muse_mode_t shown = view == MUSE_VOICE_VIEW_LISTENING ? MUSE_MODE_LISTENING
                      : view == MUSE_VOICE_VIEW_THINKING || view == MUSE_VOICE_VIEW_WORKING ? MUSE_MODE_THINKING
                      : view == MUSE_VOICE_VIEW_SPEAKING ? MUSE_MODE_SPEAKING : call ? MUSE_MODE_IDLE : mode;

    muse_tui_face_t f = {
        .wifi_bars = (int8_t)(!online ? -1 : w.rssi > -55 ? 4 : w.rssi > -65 ? 3 : w.rssi > -75 ? 2 : 1),
        .wifi_busy = w.state == MUSE_WIFI_CONNECTING,
        .ble = b.state != MUSE_BLE_OFF,
        .alarm = muse_alarm_any(),
        .battery_pct = (int8_t)(p.battery_pct > 100 ? 100 : p.battery_pct),
        .charging = p.charging,
        .usb = p.usb,
        .call_secs = call ? (int)((now_us - call_since_us) / 1000000) : -1,
        .beat = (uint32_t)(now_us / 250000),
        .pet = (uint8_t)pet_frame(mode, view, online, now_us),
        /* It bobs while idle, out of a call (a call's CPU and SPI are the call's). */
        .bob = !call && mode == MUSE_MODE_IDLE && online && (now_us / (PET_FRAME_MS * 2000)) % 2,
        .color = mode_color(shown),
        .meter = -1,
    };

    /* The line under the pet: a volume just set, the level while listening, or what is going on. */
    int vol = atomic_exchange(&s_volume_hint, 0);
    if (vol) {
        s_volume_shown = vol - 1;
        s_volume_until_us = now_us + 1500000;
    }
    muse_state_presence(&presence, presence_text, sizeof(presence_text), &presence_version);
    const char *call_label = call ? muse_voice_call_label() : NULL;
    if (now_us < s_volume_until_us) {
        snprintf(label, sizeof(label), TUI_T("Volume %d%%", "音量 %d%%"), s_volume_shown);
        f.label = label;
        f.color = TUI_TEXT;
        f.pet = (uint8_t)pet_frame(mode, view, online, now_us);
    } else if (shown == MUSE_MODE_LISTENING) {
        int lit = (int)(muse_state_level() * TUI_METER_MAX + 0.5f);
        f.meter = (int8_t)(lit < 0 ? 0 : lit > TUI_METER_MAX ? TUI_METER_MAX : lit);
        f.label = "";
    } else if (view == MUSE_VOICE_VIEW_CONNECTING) {
        f.label = TUI_T("Calling", "撥號中");
    } else if (view == MUSE_VOICE_VIEW_ENDING) {
        f.label = TUI_T("Call ended", "通話結束");
    } else if (shown != MUSE_MODE_IDLE) {
        f.label = mode_label(shown, now_us);
    } else if (call) {
        f.label = call_label && call_label[0] && view != MUSE_VOICE_VIEW_READY ? call_label : "";
    } else if ((presence == MUSE_PRESENCE_BUSY || presence == MUSE_PRESENCE_APPROVAL) && presence_text[0]) {
        f.label = presence_text;
    } else {
        f.label = idle_label(w.state);
    }
    if (muse_tui_text_width(f.label) > TUI_W) {
        f.label = "";   /* a label that doesn't fit says nothing rather than half */
    }

    /* Link's setup prompt, a phone's pairing code, an alarm that rings, or the caption. */
    static char ring[MUSE_ALARM_LABEL_MAX];
    bool confirm = !b.passkey && muse_link_state() == MUSE_LINK_CONFIRM;
    bool ringing = !confirm && !b.passkey && muse_alarm_ringing(ring, sizeof(ring));
    s_card = confirm || b.passkey;
    if (ringing) {
        f.card[0] = TUI_T("Alarm", "鬧鐘");
        f.card[1] = ring[0] ? ring : TUI_T("Time's up", "時間到了");
        f.card[2] = TUI_T("Any button stops it", "按任一鍵關閉");
        if (muse_tui_text_width(f.card[1]) > TUI_W) {
            f.card[1] = TUI_T("Time's up", "時間到了");   /* too long for the card: the bottom line runs it */
        }
        f.color = TUI_YELLOW;
        f.pet = (uint8_t)((now_us / 300000) % 2 ? TUI_PET_HAPPY : TUI_PET_LISTEN_A);
        f.bob = (now_us / 300000) % 2;
        prompt_gone();
    } else if (confirm) {
        f.card[0] = TUI_T("Pair with Muse app", "與 Muse App 配對");
        f.card[1] = TUI_T("Press OK", "請按 OK");
        f.card[2] = TUI_T("to confirm", "確認配對");
    } else {
        prompt_gone();
        if (b.passkey) {
            snprintf(code, sizeof(code), "%06lu", (unsigned long)b.passkey);
            f.card[0] = TUI_T("Pairing code", "配對碼");
            f.card[1] = code;
            f.card[2] = TUI_T("Enter it on your phone", "請在手機上輸入");
        } else {
            muse_state_caption(caption, sizeof(caption), &caption_version);
            if (caption[0]) {
                muse_state_caption_shown();   /* on show: a pending hint's stay runs */
            }
            f.caption = caption_local(caption);
            f.caption_reply = shown == MUSE_MODE_SPEAKING;
        }
    }

    /* The look's events (muse_tui_skin.h), and the pet's answer to the latest while it lasts. */
    {
        static bool first = true, was_call, was_usb, was_ring;
        static muse_mode_t was_shown;
        static int8_t was_batt;
        static uint32_t was_notifies;
        static long was_hour;
        static int64_t idle_from_us, last_tick_us;
        extern uint32_t muse_nudge_notifies(void);
        bool idle = shown == MUSE_MODE_IDLE && !call && online;
        long hour = (long)(time(NULL) / 3600);
        if (!first) {
            if (now_us - last_tick_us > 2000000) react(TUI_EV_WAKE, now_us);   /* the face is back */
            if (idle && !idle_from_us) idle_from_us = now_us;
            if (!idle) idle_from_us = 0;
            if (idle && now_us - idle_from_us > 180 * 1000000LL) {
                idle_from_us = now_us;
                react(TUI_EV_IDLE, now_us);
            }
            if (hour != was_hour && hour > 1700000000 / 3600) react(TUI_EV_HOUR, now_us);
            if (f.battery_pct >= 0 && f.battery_pct < 20 && was_batt >= 20) react(TUI_EV_LOW, now_us);
            if (p.usb && !was_usb) react(TUI_EV_CHARGE, now_us);
            if (shown != was_shown && shown == MUSE_MODE_LISTENING) react(TUI_EV_TALK, now_us);
            if (shown != was_shown && shown == MUSE_MODE_SPEAKING) react(TUI_EV_REPLY, now_us);
            if (was_call && !call) react(TUI_EV_BYE, now_us);
            if (call && !was_call) react(TUI_EV_CALL, now_us);
            if (muse_nudge_notifies() != was_notifies) react(TUI_EV_NOTIFY, now_us);
            if (ringing && !was_ring) react(TUI_EV_ALARM, now_us);
        }
        first = false;
        last_tick_us = now_us;
        was_call = call;
        was_usb = p.usb;
        was_ring = ringing;
        was_shown = shown;
        was_batt = f.battery_pct;
        was_notifies = muse_nudge_notifies();
        was_hour = hour;
        int play = atomic_exchange(&s_play, -1);
        if (play >= 0) {
            react(play, now_us);
        }
        muse_tui_react_t r;
        if (s_react >= 0 && (now_us >= s_react_until_us || !muse_tui_skin_rule(s_react, &r))) {
            s_react = -1;
        }
        if (s_react >= 0 && !confirm && !b.passkey) {
            bool odd = (now_us / (PET_FRAME_MS * 1000)) & 1;
            f.pet = odd ? r.b : r.a;
            f.bob = !call && odd;
            if (r.color) {
                f.color = r.color;
            }
            if (r.label[0] && f.meter < 0 && muse_tui_text_width(r.label) <= TUI_W) {
                f.label = r.label;
            }
        }
    }

    /* The bottom line: the gadget's name until it is set up, then Muse's note, else the time. */
    static char info[MUSE_TUI_INFO_MAX];
    static uint32_t info_version;
    static int info_x;
    info_take(info, &info_version, &info_x, now_us);
    if (ringing) {
        f.info = ring;
        int w = muse_tui_text_width(ring);
        if (w > TUI_W - 2 * TUI_MARGIN) {
            info_x = (info_x + TICKER_STEP) % (w + TUI_TICKER_GAP);
            f.info_x = info_x;
        } else if (f.card[1] == ring) {
            f.info = "";   /* the card has it */
        }
    } else if (s_card) {
        f.info = "";
    } else if (!paired) {
        f.info = b.name;   /* the name a phone looks for */
        if (muse_tui_text_width(f.info) > TUI_W - 2 * TUI_MARGIN && strrchr(f.info, '-')) {
            f.info = strrchr(f.info, '-');   /* too long: the end of it, which tells this one from others */
        }
        f.info_dim = true;
    } else if (info[0]) {
        f.info = info;
        int w = muse_tui_text_width(info);
        if (w > TUI_W - 2 * TUI_MARGIN) {
            /* A ticker, from its start each time the note changes. A call's CPU and SPI are the call's: it waits. */
            if (!call) {
                info_x = (info_x + TICKER_STEP) % (w + TUI_TICKER_GAP);
            }
            f.info_x = info_x;
        }
    } else {
        static char clock[40];
        clock_text(clock, sizeof(clock));
        f.info = clock;
        f.info_dim = true;
    }

    char *look = atomic_exchange(&s_look_out, NULL);
    if (look) {
        look_write(look, s_look_cap, &f);
        atomic_store(&s_look_done, true);
        xTaskNotifyGive(s_look_task);
    }
    muse_tui_face_draw(&f);
    if (confirm) {
        s_prompt_up = true;
        muse_link_prompt_shown();   /* its lines are on the panel (each line waits for its transfer): it arms */
    }
}

/* ─── The loop ──────────────────────────────────────────────────────────── */

static void apply_brightness(int pct)
{
    if (pct != s_brightness) {
        muse_board->set_brightness(pct);
        s_brightness = pct;
    }
}

static void ui_task(void *arg)
{
    (void)arg;
    bool menu = false;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, atomic_load(&s_paused) ? portMAX_DELAY
                                  : pdMS_TO_TICKS(atomic_load(&s_dark) ? 200 : muse_voice_in_call() ? CALL_TICK_MS : TICK_MS));
        if (atomic_load(&s_paused)) {
            continue;
        }
        int64_t now_us = esp_timer_get_time();
        bool asleep = muse_state_asleep();
        if (asleep && !atomic_load(&s_dark)) {
            atomic_store(&s_dark, true);
            prompt_gone();   /* a setup prompt on a dark screen isn't on show: it arms again once lit */
            muse_menu_close();
            apply_brightness(0);
            if (muse_board->panel_sleep) {
                muse_board->panel_sleep(true);
            }
            continue;
        }
        if (!asleep && atomic_load(&s_dark)) {
            atomic_store(&s_dark, false);
            if (muse_board->panel_sleep) {
                muse_board->panel_sleep(false);
            }
            muse_tui_face_invalidate();
            muse_tui_menu_invalidate();
        }
        if (atomic_load(&s_dark)) {
            continue;
        }

        /* The look changed (pet.script): the colours under everything may have. */
        static uint32_t skin_seen;
        if (muse_tui_skin_version() != skin_seen) {
            skin_seen = muse_tui_skin_version();
            muse_tui_fill(0, TUI_H, TUI_BLACK);
            muse_tui_face_invalidate();
            muse_tui_menu_invalidate();
        }

        /* A prompt or a pairing code shows over the menu: the menu goes. */
        if (menu && (muse_link_state() == MUSE_LINK_CONFIRM || (muse_voice_in_call() && !muse_tui_menu_reviewing()))) {
            muse_menu_close();
        }
        bool closed = false;
        bool now_menu = muse_tui_menu_tick(now_us, &closed);
        if (now_menu && !menu) {
            prompt_gone();
        }
        if (closed || (menu && !now_menu)) {
            muse_tui_fill(0, TUI_H, TUI_BLACK);
            muse_tui_face_invalidate();
        }
        menu = now_menu;
        if (!menu) {
            face_tick(now_us);
        }
        int preview = atomic_load(&s_preview_brightness);
        apply_brightness(preview >= 0 ? preview : muse_settings_brightness());   /* after the first frame is drawn */
    }
}

/* ─── muse_ui.h ─────────────────────────────────────────────────────────── */

esp_err_t muse_ui_start(void)
{
    muse_link_set_prompt_ui();   /* the pairing card draws Link's prompt: each one arms once its lines are on the panel */
    esp_lcd_panel_io_handle_t io = NULL;
    s_panel = muse_tui_board_panel(&io);
    s_sent = xSemaphoreCreateBinary();
    muse_tui_band = heap_caps_malloc(TUI_W * TUI_BAND_ROWS * sizeof(uint16_t), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_panel || !io || !s_sent || !muse_tui_band) {
        ESP_LOGE(TAG, "no panel or memory");
        return ESP_FAIL;
    }
    const esp_lcd_panel_io_callbacks_t cbs = { .on_color_trans_done = on_sent };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io, &cbs, NULL));
    muse_tui_fill(0, TUI_H, TUI_BLACK);

    /* A page of reply: the caption's lines, of Latin letters (about 13 px each) or of hanzi (TUI_EM). */
    muse_state_set_page((TUI_W - 2 * TUI_MARGIN) / 13, TUI_CAPTION_LINES);
#if CONFIG_MUSE_CJK_FONT
    muse_state_set_cjk_page((TUI_W - 2 * TUI_MARGIN) / TUI_EM, TUI_CAPTION_LINES);
#endif
    muse_state_show_presence(true);
    muse_tui_skin_load();
    muse_tui_menu_init();
    muse_nudge_start();
    if (xTaskCreatePinnedToCore(ui_task, "muse_tui", UI_STACK, NULL, MUSE_UI_PRIORITY, &s_task, MUSE_UI_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UI up: %dx%d text mode, %d-row strips", TUI_W, TUI_H, TUI_BAND_ROWS);
    return ESP_OK;
}

void muse_tui_display_pause(bool pause)
{
    atomic_store(&s_paused, pause);
    if (!pause && s_task) {
        xTaskNotifyGive(s_task);
    }
}

unsigned muse_tui_stack_free(void)
{
    return s_task ? (unsigned)uxTaskGetStackHighWaterMark(s_task) : 0;
}

bool muse_ui_dark(void)
{
    return atomic_load(&s_dark);
}

void muse_ui_page_name(char *buf, size_t n)
{
    strlcpy(buf, muse_menu_is_open() ? "menu" : "face", n);
}

bool muse_ui_face_active(void)
{
    return !muse_menu_is_open();
}

void muse_ui_show_face(void)
{
    muse_menu_close();
}

void muse_ui_show_volume_hint(int volume)
{
    atomic_store(&s_volume_hint, (volume < 0 ? 0 : volume > 100 ? 100 : volume) + 1);
}

void muse_ui_preview_brightness(int pct)
{
    atomic_store(&s_preview_brightness, pct);
}

bool muse_ui_card_shown(void)
{
    return s_card;
}

/* What the LVGL UI has and this one doesn't: touch, pages by name, images, the avatar's picture, snapshots. */
void muse_ui_app_brightness(int pct) { (void)pct; }
bool muse_ui_volume_swiping(void) { return false; }
bool muse_ui_has_hold_region(void) { return false; }
bool muse_ui_touch_swiped(void) { return false; }
bool muse_ui_swiping(void) { return false; }
void muse_ui_goto(const char *page) { (void)page; }
bool muse_ui_run_in_lvgl(void (*fn)(const char *arg), const char *arg) { (void)fn; (void)arg; return false; }
void muse_ui_cards_changed(void) {}
void muse_ui_set_swipe_enabled(bool enabled) { (void)enabled; }
bool muse_ui_text_size_applies(void) { return false; }
bool muse_ui_image_size(int *w, int *h) { (void)w; (void)h; return false; }
bool muse_ui_image_round(void) { return false; }
int muse_ui_image_bits(void) { return 0; }
void muse_ui_image_done(void) {}
bool muse_ui_image_draw(int x, int y, int w, int h, const uint16_t *pixels) { (void)x; (void)y; (void)w; (void)h; (void)pixels; return false; }
void muse_ui_image_hide(void) {}
void muse_ui_image_hide_after(int ms) { (void)ms; }
void muse_ui_face_bg_set(uint16_t *px) { heap_caps_free(px); }      /* takes it */
void muse_ui_face_plain_set(uint16_t *px) { heap_caps_free(px); }   /* takes it */
const void *muse_ui_face_image(uint32_t *ver) { (void)ver; return NULL; }
void muse_ui_camera_hint(bool visible) { (void)visible; }
bool muse_ui_update_prompt_shown(void) { return false; }
int muse_ui_rotation(void) { return 0; }

void muse_ui_request_snapshot(void)
{
    muse_console_write("\nSNAP OFF\n", 10);   /* so snap.py can say why */
}

void muse_ui_redraw_cost(int n, uint32_t *min_us, uint32_t *avg_us, uint32_t *max_us)
{
    (void)n;
    *min_us = *avg_us = *max_us = 0;
}
