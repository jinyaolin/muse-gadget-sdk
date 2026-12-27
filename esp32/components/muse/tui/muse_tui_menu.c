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
 * The button menu in text mode: muse_menu.h for CONFIG_MUSE_UI_TEXT, in place of muse_menu.c, with its rows, values
 * and pages. Down steps, OK acts, Up steps back; a setting cycles through its values on each OK.
 */
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_menu.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_nudge.h"
#include "muse_tui_priv.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_menu";

#define IDLE_CLOSE_US (30 * 1000000LL)   /* back to the face if left alone */
#define REFRESH_US 250000
#define Y_TITLE 2
#define Y_ROWS 32
#define ROW_H TUI_CELL
#define VISIBLE_ROWS 9
#define Y_HINT 288

typedef enum {
    ITEM_VOLUME,
    ITEM_SPEAKER,
    ITEM_BRIGHTNESS,
    ITEM_MIC,
    ITEM_SLEEP,
    ITEM_BEAT,
    ITEM_PHONE,
    ITEM_WIFI,
    ITEM_INFO,
    ITEM_RESET,
    ITEM_SLEEP_NOW,
    ITEM_POWER,
    ITEM_CLOSE,
    ITEM_COUNT,
} item_t;

static const char *const ITEM_NAMES[ITEM_COUNT] = {
    [ITEM_VOLUME] = TUI_T("Volume", "音量"),
    [ITEM_SPEAKER] = TUI_T("Speaker", "喇叭"),
    [ITEM_BRIGHTNESS] = TUI_T("Brightness", "亮度"),
    [ITEM_MIC] = TUI_T("Mic gain", "麥克風增益"),
    [ITEM_SLEEP] = TUI_T("Auto-sleep", "自動休眠"),
    [ITEM_BEAT] = TUI_T("Heartbeat", "心跳"),
    [ITEM_PHONE] = TUI_T("Phone setup", "手機設定"),
    [ITEM_WIFI] = "Wi-Fi",
    [ITEM_INFO] = TUI_T("Status", "狀態"),
    [ITEM_RESET] = TUI_T("Reset pairing", "重設配對"),
    [ITEM_SLEEP_NOW] = TUI_T("Screen off", "關閉螢幕"),
    [ITEM_POWER] = TUI_T("Power off", "關機"),
    [ITEM_CLOSE] = TUI_T("Close menu", "離開選單"),
};

/* Ascending; OK moves to the next one and wraps. */
static const int VOLUME_STEPS[] = { 10, 25, 40, 55, 70, 85, 100 };
static const int BRIGHT_STEPS[] = { 10, 25, 50, 75, 100 };
static const int GAIN_STEPS[] = { 0, 6, 12, 18, 24, 30, 36 };
static const int SLEEP_STEPS[] = { 0, 30, 60, 120, 300, 600 };
static const int BEAT_STEPS[] = { 0, 15, 30, 60, 120, 240 };   /* minutes between heartbeats; 0: off */
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

typedef enum { VIEW_CLOSED, VIEW_LIST, VIEW_STATUS, VIEW_POWER, VIEW_RESET } view_t;

static QueueHandle_t s_keys;
static volatile bool s_open;
static view_t s_view;
static int s_sel, s_first;
static int64_t s_last_key_us, s_next_refresh_us;
static bool s_clear;                         /* the screen isn't the menu's yet: clear it, then draw everything */
static uint32_t s_shown[VISIBLE_ROWS + 2];   /* the rows, the title and the hint, as last drawn (hashed) */

static uint32_t hash(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

/* Slot's line at y: drawn if it changed. */
static void row_show(int slot, int y, int x, const char *text, uint16_t fg, const char *right, uint16_t bg)
{
    uint32_t h = hash(2166136261u, text, strlen(text));
    h = hash(h, right ? right : "", right ? strlen(right) : 0);
    h = hash(h, &fg, sizeof(fg));
    h = hash(h, &bg, sizeof(bg)) | 1;
    if (h == s_shown[slot]) {
        return;
    }
    s_shown[slot] = h;
    if (right) {
        muse_tui_line2(y, x, text, fg, right, TUI_ACCENT, bg);
    } else {
        muse_tui_line(y, x, text, fg, bg);
    }
}

static int value_step(const int *steps, int n, int cur, int direction)
{
    if (direction < 0) {
        for (int i = n - 1; i >= 0; --i) if (steps[i] < cur) return steps[i];
        return steps[n - 1];
    }
    for (int i = 0; i < n; ++i) if (steps[i] > cur) return steps[i];
    return steps[0];
}

static const char *on_off(bool on)
{
    return on ? TUI_T("On", "開") : TUI_T("Off", "關");
}

static void value_text(int item, char *buf, size_t n)
{
    static const char *const WIFI_VALUES[] = {
        TUI_T("Off", "關"), TUI_T("Not set", "未設定"), TUI_T("Joining", "連線中"),
        TUI_T("On", "開"),  TUI_T("Failed", "失敗"),    TUI_T("Not found", "找不到"),
    };
    static muse_wifi_status_t w;
    int secs;
    switch (item) {
    case ITEM_VOLUME:
        snprintf(buf, n, "%d%%", muse_settings_volume());
        break;
    case ITEM_SPEAKER:
        strlcpy(buf, on_off(muse_settings_speaker_on()), n);
        break;
    case ITEM_BRIGHTNESS:
        snprintf(buf, n, "%d%%", muse_settings_brightness());
        break;
    case ITEM_MIC:
        snprintf(buf, n, "%d dB", muse_settings_mic_gain());
        break;
    case ITEM_SLEEP:
        secs = muse_settings_sleep_s();
        if (!secs) {
            strlcpy(buf, TUI_T("Never", "永不"), n);
        } else if (secs < 60) {
            snprintf(buf, n, TUI_T("%d s", "%d 秒"), secs);
        } else {
            snprintf(buf, n, TUI_T("%d min", "%d 分"), secs / 60);
        }
        break;
    case ITEM_BEAT:
        secs = muse_heartbeat_minutes();
        if (!secs) {
            strlcpy(buf, TUI_T("Off", "關"), n);
        } else if (secs < 60) {
            snprintf(buf, n, TUI_T("%d min", "%d 分"), secs);
        } else {
            snprintf(buf, n, TUI_T("%d h", "%d 小時"), secs / 60);
        }
        break;
    case ITEM_PHONE:
        strlcpy(buf, on_off(muse_settings_ble_on()), n);
        break;
    case ITEM_WIFI:
        muse_wifi_status(&w);
        strlcpy(buf, (unsigned)w.state < (unsigned)COUNT(WIFI_VALUES) ? WIFI_VALUES[w.state] : "?", n);
        break;
    default:
        buf[0] = '\0';
        break;
    }
}

/* A page's lines, one after another in buf, each ending in a newline. */
static void page_text(view_t view, char *buf, size_t n)
{
    static muse_wifi_status_t w;
    static muse_chat_status_t h;
    static muse_ble_status_t b;
    if (view == VIEW_POWER) {
        snprintf(buf, n, TUI_T("Turn Muse off?\n\nAny button turns\nit back on.\n", "要關機嗎？\n\n按任一按鍵即可\n重新開機。\n"));
        return;
    }
    if (view == VIEW_RESET) {
        snprintf(buf, n, TUI_T("Forget Wi-Fi and\nthe Muse app\npairing, then\nrestart?\n", "清除 Wi-Fi 與 Muse\nApp 的配對後重新\n啟動嗎？\n"));
        return;
    }
    muse_wifi_status(&w);
    muse_chat_status(&h);
    muse_ble_status(&b);
    muse_power_t p = muse_state_power();
    char batt[16] = "USB";
    if (p.battery_pct >= 0) {
        snprintf(batt, sizeof(batt), "%d%%%s", p.battery_pct, p.charging ? " +" : "");
    }
    snprintf(buf, n, "Wi-Fi %.12s\nIP %s\nLink %.13s\nMuse %.13s\n%s %.12s\n%s %s\nVer %.14s\n",
             w.state == MUSE_WIFI_CONNECTED ? w.ssid : w.state == MUSE_WIFI_OFF ? "off" : "offline",
             w.state == MUSE_WIFI_CONNECTED ? w.ip : "-", muse_link_state_name(muse_link_state()),
             muse_chat_state_name(h.state), TUI_T("Phone", "手機"),
             b.state == MUSE_BLE_OFF ? "off" : b.state == MUSE_BLE_CONNECTED ? "connected" : b.name,
             TUI_T("Power", "電量"), batt, esp_app_get_description()->version);
}

static void draw(void)
{
    char buf[224], value[24];
    if (s_clear) {
        s_clear = false;
        muse_tui_fill(0, TUI_H, TUI_BLACK);
        memset(s_shown, 0, sizeof(s_shown));
    }
    const char *title = s_view == VIEW_STATUS ? TUI_T("STATUS", "狀態")
                      : s_view == VIEW_POWER ? TUI_T("POWER OFF", "關機")
                      : s_view == VIEW_RESET ? TUI_T("RESET", "重設配對") : TUI_T("MENU", "選單");
    row_show(VISIBLE_ROWS, Y_TITLE, TUI_CENTER, title, TUI_DIM, NULL, TUI_BLACK);
    const char *hint;
    if (s_view == VIEW_LIST) {
        if (s_sel < s_first) {
            s_first = s_sel;
        } else if (s_sel >= s_first + VISIBLE_ROWS) {
            s_first = s_sel - VISIBLE_ROWS + 1;
        }
        for (int r = 0; r < VISIBLE_ROWS; r++) {
            int item = s_first + r;
            if (item >= ITEM_COUNT) {
                row_show(r, Y_ROWS + r * ROW_H, 16, "", TUI_TEXT, NULL, TUI_BLACK);
                continue;
            }
            value_text(item, value, sizeof(value));
            row_show(r, Y_ROWS + r * ROW_H, 16, ITEM_NAMES[item], item == ITEM_POWER ? TUI_DANGER : TUI_TEXT, value,
                     item == s_sel ? TUI_SELECTED : TUI_BLACK);
        }
        hint = TUI_T("DOWN:next OK:pick", "下鍵:下一項 OK:選擇");
    } else {
        page_text(s_view, buf, sizeof(buf));
        const char *p = buf;
        for (int r = 0; r < VISIBLE_ROWS; r++) {
            char line[40] = "";
            if (*p) {
                const char *end = strchr(p, '\n');
                size_t len = end ? (size_t)(end - p) : strlen(p);
                memcpy(line, p, len < sizeof(line) - 1 ? len : sizeof(line) - 1);
                line[len < sizeof(line) - 1 ? len : sizeof(line) - 1] = '\0';
                p = end ? end + 1 : p + len;
            }
            row_show(r, Y_ROWS + r * ROW_H, 12, line, TUI_TEXT, NULL, TUI_BLACK);
        }
        hint = s_view == VIEW_STATUS ? TUI_T("Any button: back", "按任一鍵返回")
             : s_view == VIEW_POWER ? TUI_T("OK:off  DOWN:no", "OK:關機 下鍵:取消")
                                    : TUI_T("OK:reset  DOWN:no", "OK:重設 下鍵:取消");
    }
    row_show(VISIBLE_ROWS + 1, Y_HINT, TUI_CENTER, hint,
             s_view == VIEW_POWER || s_view == VIEW_RESET ? TUI_DANGER : TUI_DIM, NULL, TUI_BLACK);
}

static void show(view_t view)
{
    s_view = view;
    draw();
}

static void activate(int item)
{
    ESP_LOGI(TAG, "select %d", item);
    switch (item) {
    case ITEM_VOLUME:
        muse_settings_set_volume(value_step(VOLUME_STEPS, COUNT(VOLUME_STEPS), muse_settings_volume(), 1));
        muse_voice_request_chirp();
        break;
    case ITEM_SPEAKER:
        muse_settings_set_speaker_on(!muse_settings_speaker_on());
        break;
    case ITEM_BRIGHTNESS:
        muse_settings_set_brightness(value_step(BRIGHT_STEPS, COUNT(BRIGHT_STEPS), muse_settings_brightness(), 1));
        break;
    case ITEM_MIC:
        muse_settings_set_mic_gain(value_step(GAIN_STEPS, COUNT(GAIN_STEPS), muse_settings_mic_gain(), 1));
        break;
    case ITEM_SLEEP:
        muse_settings_set_sleep_s(value_step(SLEEP_STEPS, COUNT(SLEEP_STEPS), muse_settings_sleep_s(), 1));
        break;
    case ITEM_BEAT:
        muse_heartbeat_set_minutes(value_step(BEAT_STEPS, COUNT(BEAT_STEPS), muse_heartbeat_minutes(), 1));
        break;
    case ITEM_PHONE:
        muse_ble_phone_setup(!muse_settings_ble_on());
        break;
    case ITEM_WIFI:
        muse_settings_set_wifi_on(!muse_settings_wifi_on());
        break;
    case ITEM_INFO:
        show(VIEW_STATUS);
        return;
    case ITEM_SLEEP_NOW:
        muse_menu_close();
        muse_state_set_asleep(true);
        return;
    case ITEM_RESET:
        show(VIEW_RESET);
        return;
    case ITEM_POWER:
        show(VIEW_POWER);
        return;
    default:
        muse_menu_close();
        return;
    }
    draw();
}

/* Only OK confirms a reset or a power-off; Up and Down never do. */
static void handle(muse_menu_key_t key)
{
    switch (s_view) {
    case VIEW_CLOSED:
        ESP_LOGI(TAG, "open");
        s_sel = s_first = 0;
        s_clear = true;
        s_open = true;
        show(VIEW_LIST);
        break;
    case VIEW_LIST:
        if (key == MUSE_MENU_BACK) {
            muse_menu_close();
        } else if (key == MUSE_MENU_DOWN || key == MUSE_MENU_UP) {
            s_sel = (s_sel + (key == MUSE_MENU_UP ? ITEM_COUNT - 1 : 1)) % ITEM_COUNT;
            draw();
        } else if (key == MUSE_MENU_SELECT) {
            activate(s_sel);
        }
        break;
    case VIEW_STATUS:
        show(VIEW_LIST);
        break;
    case VIEW_POWER:
    case VIEW_RESET:
        if (key == MUSE_MENU_SELECT) {
            bool power = s_view == VIEW_POWER;
            muse_menu_close();
            if (power) {
                muse_input_request_power_off();
            } else {
                muse_state_set_caption("Resetting...");
                muse_link_reset_setup();
            }
        } else {
            show(VIEW_LIST);
        }
        break;
    }
}

void muse_menu_key(muse_menu_key_t key)
{
    if (muse_alarm_dismiss()) {
        return;   /* an alarm rang: the key stops it and does nothing else */
    }
    if (s_keys) {
        uint8_t k = (uint8_t)key;
        xQueueSend(s_keys, &k, 0);
    }
}

bool muse_menu_is_open(void)
{
    return s_open;
}

void muse_tui_menu_init(void)
{
    s_keys = xQueueCreate(8, sizeof(uint8_t));
}

void muse_tui_menu_invalidate(void)
{
    s_clear = true;
}

bool muse_tui_menu_tick(int64_t now_us, bool *closed)
{
    bool was = s_view != VIEW_CLOSED;
    uint8_t k;
    while (s_keys && xQueueReceive(s_keys, &k, 0) == pdTRUE) {
        s_last_key_us = now_us;
        handle((muse_menu_key_t)k);
    }
    if (s_view != VIEW_CLOSED && now_us - s_last_key_us > IDLE_CLOSE_US) {
        muse_menu_close();
    }
    if (s_view == VIEW_CLOSED) {
        *closed = was;
        return false;
    }
    if (now_us >= s_next_refresh_us) {
        s_next_refresh_us = now_us + REFRESH_US;
        draw();   /* a value that changed under it (the Wi-Fi's state), or a wake's clear */
    }
    return true;
}

bool muse_menu_tick(float now)
{
    (void)now;
    return s_open;
}

void muse_menu_close(void)
{
    s_view = VIEW_CLOSED;
    s_open = false;
}
