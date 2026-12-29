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
#include "nvs.h"

#include "muse_nudge.h"
#include "muse_tui_log.h"
#include "muse_tui_priv.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_menu";

#define IDLE_CLOSE_US (30 * 1000000LL)   /* back to the face if left alone */
#define IDLE_TYPING_US (180 * 1000000LL) /* ...but a password takes its time */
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
    ITEM_OFF,
    ITEM_BEAT,
    ITEM_CALL,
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
    [ITEM_OFF] = TUI_T("Auto-off", "自動關機"),
    [ITEM_BEAT] = TUI_T("Heartbeat", "心跳"),
    [ITEM_CALL] = TUI_T("Calls", "通話"),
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
static const int OFF_STEPS[] = { 0, 30, 60, 120 };   /* minutes with nobody there before it powers off; 0: never */
static const int BEAT_STEPS[] = { 0, 15, 30, 60, 120, 240 };   /* minutes between heartbeats; 0: off */
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

typedef enum {
    VIEW_CLOSED, VIEW_LIST, VIEW_STATUS, VIEW_POWER, VIEW_RESET,
    /* Wi-Fi: the networks; one's password, a group of characters at a time; a group's characters; how the join
     * goes; forgetting a saved one. */
    VIEW_WIFI, VIEW_PASS, VIEW_CHARS, VIEW_JOIN, VIEW_FORGET,
    VIEW_SAVED,   /* a saved network: join it, type its password again, forget it */
    VIEW_HISTORY, /* the talk so far, a page at a time (muse_tui_log.h); the talk key still talks */
} view_t;

static QueueHandle_t s_keys;
static volatile bool s_open;
static volatile view_t s_view;
/* The review page: where the log's lines start, the first one shown, and what ends it (more talk, another mode). */
#define HIST_LINES 160
#define HIST_X 12
#define HIST_W (TUI_W - 2 * HIST_X)
static uint16_t s_hist_at[HIST_LINES];
static int s_hist_n, s_hist_top;
static uint32_t s_hist_version;
static muse_mode_t s_hist_mode;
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
    h = hash(h, &x, sizeof(x));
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

/* How two quick presses' call takes the caller's voice: only while OK is held, or all the while (the mic shut
 * while Muse is heard). Kept in NVS. */
static uint8_t s_handsfree;   /* 0: hold OK; 1: hands-free; 2: hands-free behind the noise gate */

bool muse_tui_call_handsfree(void)
{
    return s_handsfree != 0;
}

/* Hands-free outdoors: what isn't the caller's voice goes up as silence, so Muse hears when a sentence has ended
 * (muse_voice.c, the call's noise gate). */
bool muse_tui_call_noise_gate(void)
{
    return s_handsfree == 2;
}

static void handsfree_set(uint8_t on)
{
    s_handsfree = on;
    nvs_handle_t h;
    if (nvs_open("muse_tui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "handsfree", on);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "calls: %s", on == 2 ? "hands-free, noise gate" : on ? "hands-free" : "hold to talk");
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
    case ITEM_OFF:
        secs = muse_auto_off_minutes();
        if (!secs) {
            strlcpy(buf, TUI_T("Never", "永不"), n);
        } else if (secs < 60) {
            snprintf(buf, n, TUI_T("%d min", "%d 分"), secs);
        } else {
            snprintf(buf, n, TUI_T("%d h", "%d 小時"), secs / 60);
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
    case ITEM_CALL:
        strlcpy(buf, s_handsfree == 2 ? TUI_T("Free, gated", "免持降噪")
                     : s_handsfree ? TUI_T("Hands-free", "免持") : TUI_T("Hold OK", "按住說"), n);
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

/* ─── Wi-Fi: pick a network, type its password with three keys ──────────── */

/* A view that is a list made as it goes: its rows, the one selected and the first on show. */
#define DYN_MAX 30
typedef struct {
    char text[MUSE_SSID_MAX + 1];
    char right[10];
    uint16_t fg;
    int8_t tag;   /* what the row is, to its view */
} dyn_row_t;
static dyn_row_t s_dyn[DYN_MAX];
static int s_dyn_n, s_dyn_sel, s_dyn_first;

static dyn_row_t *dyn_add(const char *text, const char *right, uint16_t fg, int tag)
{
    if (s_dyn_n >= DYN_MAX) {
        return NULL;
    }
    dyn_row_t *r = &s_dyn[s_dyn_n++];
    strlcpy(r->text, text, sizeof(r->text));
    strlcpy(r->right, right ? right : "", sizeof(r->right));
    r->fg = fg;
    r->tag = (int8_t)tag;
    return r;
}

/* The password's characters, a few to a row: a row is picked first, then the character in it. */
static const char *const CHAR_GROUPS[] = {
    "abcdef", "ghijkl", "mnopqr", "stuvwx", "yz",
    "ABCDEF", "GHIJKL", "MNOPQR", "STUVWX", "YZ",
    "012345", "6789",
    "!@#$%^", "&*()-_", "=+[]{}", ";:'\",.", "<>/?\\|", "`~ ",
};
enum {
    TAG_NET_SAVED = -1, TAG_NET_NEW = -2, TAG_TOGGLE = -3, TAG_SCAN = -4, TAG_BACK = -5, TAG_DONE = -6, TAG_DELETE = -7,
    TAG_JOIN = -8, TAG_RETYPE = -9, TAG_FORGET = -10,
};

static char s_ssid[MUSE_SSID_MAX + 1], s_pass[MUSE_PASS_MAX + 1];
static bool s_secure;
static int s_group;            /* the row of CHAR_GROUPS that is open */
static uint32_t s_scan_gen;
static const char *s_pass_note;   /* why the password can't be used yet */

static void wifi_rows(void)
{
    static muse_wifi_saved_t saved[MUSE_WIFI_SAVED_MAX];
    static muse_wifi_ap_t aps[12];
    static muse_wifi_status_t w;
    muse_wifi_status(&w);
    s_dyn_n = 0;
    dyn_add("Wi-Fi", muse_settings_wifi_on() ? TUI_T("On", "開") : TUI_T("Off", "關"), TUI_TEXT, TAG_TOGGLE);
    int n_saved = muse_wifi_saved(saved, MUSE_WIFI_SAVED_MAX);
    for (int i = 0; i < n_saved; i++) {
        bool here = w.state == MUSE_WIFI_CONNECTED && !strcmp(w.ssid, saved[i].ssid);
        dyn_add(saved[i].ssid, here ? TUI_T("on", "連線") : TUI_T("saved", "已存"), here ? TUI_GREEN : TUI_TEXT, TAG_NET_SAVED);
    }
    int n = muse_wifi_scan_results(aps, 12, &s_scan_gen);
    for (int i = 0; i < n; i++) {
        bool known = false;
        for (int j = 0; j < n_saved; j++) {
            known = known || !strcmp(saved[j].ssid, aps[i].ssid);
        }
        if (!known && aps[i].ssid[0]) {
            dyn_row_t *r = dyn_add(aps[i].ssid, !aps[i].secure ? TUI_T("open", "開放") : aps[i].rssi > -65 ? TUI_T("good", "強")
                                                             : aps[i].rssi > -78 ? TUI_T("fair", "中") : TUI_T("weak", "弱"),
                                   TUI_DIM, TAG_NET_NEW);
            if (r) {
                r->tag = (int8_t)(aps[i].secure ? TAG_NET_NEW : TAG_NET_NEW - 100);   /* an open one: no password */
            }
        }
    }
    dyn_add(muse_wifi_scanning() ? TUI_T("Scanning...", "掃描中…") : TUI_T("Scan again", "重新掃描"), NULL, TUI_ACCENT, TAG_SCAN);
    dyn_add(TUI_T("Back", "返回"), NULL, TUI_ACCENT, TAG_BACK);
    if (s_dyn_sel >= s_dyn_n) {
        s_dyn_sel = s_dyn_n - 1;
    }
}

static void pass_rows(void)
{
    s_dyn_n = 0;
    dyn_add(TUI_T("Join", "完成並連線"), NULL, TUI_GREEN, TAG_DONE);
    dyn_add(TUI_T("Delete one", "刪除一字"), NULL, TUI_YELLOW, TAG_DELETE);
    for (int g = 0; g < COUNT(CHAR_GROUPS); g++) {
        /* A space between its characters, so each reads apart; the space itself is named. */
        char spaced[MUSE_SSID_MAX + 1];
        size_t n = 0;
        for (const char *c = CHAR_GROUPS[g]; *c && n + 8 < sizeof(spaced); c++) {
            if (*c == ' ') {
                n += strlcpy(spaced + n, TUI_T("space", "空白"), sizeof(spaced) - n);
            } else {
                spaced[n++] = *c;
            }
            spaced[n++] = ' ';
        }
        spaced[n] = '\0';
        dyn_add(spaced, NULL, TUI_TEXT, g);
    }
    dyn_add(TUI_T("Cancel", "取消"), NULL, TUI_ACCENT, TAG_BACK);
}

/* What can be done with a saved network. */
static void saved_rows(void)
{
    s_dyn_n = 0;
    dyn_add(TUI_T("Join this network", "連到這個網路"), NULL, TUI_GREEN, TAG_JOIN);
    dyn_add(TUI_T("New password", "重新輸入密碼"), NULL, TUI_TEXT, TAG_RETYPE);
    dyn_add(TUI_T("Forget it", "忘記這個網路"), NULL, TUI_DANGER, TAG_FORGET);
    dyn_add(TUI_T("Back", "返回"), NULL, TUI_ACCENT, TAG_BACK);
}

static void char_rows(void)
{
    s_dyn_n = 0;
    for (const char *c = CHAR_GROUPS[s_group]; *c; c++) {
        char one[2] = { *c, '\0' };
        dyn_add(*c == ' ' ? TUI_T("space", "空白") : one, NULL, TUI_TEXT, *c);
    }
    dyn_add(TUI_T("Back", "返回"), NULL, TUI_ACCENT, TAG_BACK);
}

/* The password so far for the title: its end, as much as the line holds, and a cursor. */
static void pass_title(char *out, size_t n)
{
    const char *from = s_pass;
    char line[MUSE_PASS_MAX + 2];
    for (;;) {
        snprintf(line, sizeof(line), "%s_", from);
        if (muse_tui_text_width(line) <= TUI_W - 2 * TUI_MARGIN || !*from) {
            break;
        }
        from++;
    }
    strlcpy(out, line, n);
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
    if (view == VIEW_FORGET) {
        snprintf(buf, n, TUI_T("%.18s\n\nForget this\nnetwork?\n", "%.18s\n\n要忘記這個網路嗎？\n"), s_ssid);
        return;
    }
    if (view == VIEW_JOIN) {
        bool mine = !strcmp(w.ssid, s_ssid);
        const char *how = w.state == MUSE_WIFI_CONNECTED && mine ? TUI_T("Connected", "已連線")
                        : w.state == MUSE_WIFI_FAILED ? TUI_T("Couldn't join.\nWrong password?", "連線失敗\n密碼可能不對")
                        : w.state == MUSE_WIFI_NOT_NEARBY ? TUI_T("Not found", "找不到這個網路") : TUI_T("Joining...", "連線中…");
        snprintf(buf, n, "%.18s\n\n%s\n%.18s\n", s_ssid, how, w.state == MUSE_WIFI_CONNECTED && mine ? w.ip : w.detail);
        return;
    }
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
    char typed[MUSE_PASS_MAX + 2];
    bool dyn = s_view == VIEW_WIFI || s_view == VIEW_PASS || s_view == VIEW_CHARS || s_view == VIEW_SAVED;
    bool typing = s_view == VIEW_PASS || s_view == VIEW_CHARS;
    const char *title = s_view == VIEW_STATUS ? TUI_T("STATUS", "狀態")
                      : s_view == VIEW_POWER ? TUI_T("POWER OFF", "關機")
                      : s_view == VIEW_RESET ? TUI_T("RESET", "重設配對")
                      : s_view == VIEW_HISTORY ? TUI_T("HISTORY", "對話紀錄")
                      : s_view == VIEW_WIFI || s_view == VIEW_JOIN || s_view == VIEW_FORGET || s_view == VIEW_SAVED ? "Wi-Fi"
                                                                                                                  : TUI_T("MENU", "選單");
    if (typing) {
        pass_title(typed, sizeof(typed));   /* what is typed so far, where the title was */
        title = typed;
    }
    row_show(VISIBLE_ROWS, Y_TITLE, typing ? TUI_MARGIN : TUI_CENTER, title, typing ? TUI_TEXT : TUI_DIM, NULL, TUI_BLACK);
    const char *hint;
    if (dyn) {
        if (s_view == VIEW_WIFI) {
            wifi_rows();   /* the scan's results as they come */
        }
        if (s_dyn_sel < s_dyn_first) {
            s_dyn_first = s_dyn_sel;
        } else if (s_dyn_sel >= s_dyn_first + VISIBLE_ROWS) {
            s_dyn_first = s_dyn_sel - VISIBLE_ROWS + 1;
        }
        for (int r = 0; r < VISIBLE_ROWS; r++) {
            int i = s_dyn_first + r;
            if (i >= s_dyn_n) {
                row_show(r, Y_ROWS + r * ROW_H, 16, "", TUI_TEXT, NULL, TUI_BLACK);
                continue;
            }
            row_show(r, Y_ROWS + r * ROW_H, 16, s_dyn[i].text, s_dyn[i].fg, s_dyn[i].right[0] ? s_dyn[i].right : NULL,
                     i == s_dyn_sel ? TUI_SELECTED : TUI_BLACK);
        }
        hint = s_view == VIEW_WIFI ? TUI_T("OK: pick a network", "OK:選擇網路")
             : s_view == VIEW_SAVED ? s_ssid
             : s_pass_note ? s_pass_note
             : s_view == VIEW_PASS ? s_ssid : TUI_T("OK: type it", "OK:輸入這個字");
    } else if (s_view == VIEW_HISTORY) {
        for (int r = 0; r < VISIBLE_ROWS; r++) {
            char line[64] = "";
            char who = s_hist_top + r < s_hist_n
                           ? muse_tui_log_line(s_hist_version, s_hist_at[s_hist_top + r], HIST_W, line, sizeof(line)) : 0;
            if (!s_hist_n && r == VISIBLE_ROWS / 2 - 1) {
                row_show(r, Y_ROWS + r * ROW_H, TUI_CENTER, TUI_T("Nothing said yet", "還沒有對話"), TUI_DIM, NULL, TUI_BLACK);
                continue;
            }
            row_show(r, Y_ROWS + r * ROW_H, HIST_X, line, who == 'U' ? TUI_ACCENT : TUI_TEXT, NULL, TUI_BLACK);
        }
        hint = s_hist_top + VISIBLE_ROWS >= s_hist_n ? (s_hist_top ? TUI_T("UP:older DOWN:close", "上:較舊 下:離開")
                                                                  : TUI_T("DOWN: close", "下鍵:離開"))
             : s_hist_top ? TUI_T("UP:older DOWN:newer", "上:較舊 下:較新") : TUI_T("DOWN: newer", "下鍵:較新");
    } else if (s_view == VIEW_LIST) {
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
        hint = s_view == VIEW_STATUS || s_view == VIEW_JOIN ? TUI_T("Any button: back", "按任一鍵返回")
             : s_view == VIEW_FORGET ? TUI_T("OK:forget DOWN:no", "OK:忘記 下鍵:返回")
             : s_view == VIEW_POWER ? TUI_T("OK:off  DOWN:no", "OK:關機 下鍵:取消")
                                    : TUI_T("OK:reset  DOWN:no", "OK:重設 下鍵:取消");
    }
    row_show(VISIBLE_ROWS + 1, Y_HINT, TUI_CENTER, hint,
             s_view == VIEW_POWER || s_view == VIEW_RESET || s_view == VIEW_FORGET || (typing && s_pass_note) ? TUI_DANGER
                                                                                                             : TUI_DIM,
             NULL, TUI_BLACK);
}

static void show(view_t view)
{
    s_view = view;
    draw();
}

/* A list view from its top. */
static void show_dyn(view_t view, int sel)
{
    s_view = view;
    if (view == VIEW_PASS) {
        pass_rows();
    } else if (view == VIEW_CHARS) {
        char_rows();
    } else if (view == VIEW_SAVED) {
        saved_rows();
    } else {
        s_dyn_n = 0;   /* VIEW_WIFI's rows are made as it draws */
    }
    s_dyn_sel = sel;
    s_dyn_first = 0;
    draw();
}

static void wifi_join(void)
{
    ESP_LOGI(TAG, "joining a network typed here (%u characters of password)", (unsigned)strlen(s_pass));
    muse_settings_set_wifi_on(true);
    muse_settings_set_wifi(s_ssid, s_pass);
    memset(s_pass, 0, sizeof(s_pass));
    show(VIEW_JOIN);
}

/* OK on a row of one of the Wi-Fi views. */
static void dyn_select(void)
{
    if (s_dyn_sel < 0 || s_dyn_sel >= s_dyn_n) {
        return;
    }
    const dyn_row_t *r = &s_dyn[s_dyn_sel];
    s_pass_note = NULL;
    if (s_view == VIEW_WIFI) {
        if (r->tag == TAG_TOGGLE) {
            muse_settings_set_wifi_on(!muse_settings_wifi_on());
            draw();
        } else if (r->tag == TAG_SCAN) {
            muse_wifi_scan();
            draw();
        } else if (r->tag == TAG_BACK) {
            show(VIEW_LIST);
        } else {
            strlcpy(s_ssid, r->text, sizeof(s_ssid));
            if (r->tag == TAG_NET_SAVED) {
                show_dyn(VIEW_SAVED, 0);
            } else {
                s_secure = r->tag == TAG_NET_NEW;
                memset(s_pass, 0, sizeof(s_pass));
                if (s_secure) {
                    show_dyn(VIEW_PASS, 2);   /* on the first row of letters */
                } else {
                    wifi_join();
                }
            }
        }
    } else if (s_view == VIEW_SAVED) {
        if (r->tag == TAG_JOIN) {
            /* No password given: the saved one is kept, and the network goes first (app_wifi_set_credentials). */
            memset(s_pass, 0, sizeof(s_pass));
            wifi_join();
        } else if (r->tag == TAG_RETYPE) {
            s_secure = true;
            memset(s_pass, 0, sizeof(s_pass));
            show_dyn(VIEW_PASS, 2);
        } else if (r->tag == TAG_FORGET) {
            show(VIEW_FORGET);
        } else {
            show_dyn(VIEW_WIFI, 0);
        }
    } else if (s_view == VIEW_PASS) {
        size_t len = strlen(s_pass);
        if (r->tag == TAG_DONE) {
            if (len < 8) {
                s_pass_note = TUI_T("At least 8 characters", "密碼至少 8 個字");
                draw();
            } else {
                wifi_join();
            }
        } else if (r->tag == TAG_DELETE) {
            if (len) {
                s_pass[len - 1] = '\0';
            }
            draw();
        } else if (r->tag == TAG_BACK) {
            memset(s_pass, 0, sizeof(s_pass));
            show_dyn(VIEW_WIFI, 0);
        } else {
            s_group = r->tag;
            show_dyn(VIEW_CHARS, 0);
        }
    } else {
        size_t len = strlen(s_pass);
        if (r->tag != TAG_BACK && len + 1 < sizeof(s_pass)) {
            s_pass[len] = (char)r->tag;
            s_pass[len + 1] = '\0';
        }
        ESP_LOGI(TAG, "password: %u characters; stack %u free", (unsigned)strlen(s_pass),
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
        show_dyn(VIEW_PASS, 2 + s_group);   /* back on the row it came from: the next character is often near */
    }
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
    case ITEM_OFF:
        muse_auto_off_set_minutes(value_step(OFF_STEPS, COUNT(OFF_STEPS), muse_auto_off_minutes(), 1));
        break;
    case ITEM_BEAT:
        muse_heartbeat_set_minutes(value_step(BEAT_STEPS, COUNT(BEAT_STEPS), muse_heartbeat_minutes(), 1));
        break;
    case ITEM_CALL:
        handsfree_set((uint8_t)((s_handsfree + 1) % 3));
        break;
    case ITEM_PHONE:
        muse_ble_phone_setup(!muse_settings_ble_on());
        break;
    case ITEM_WIFI:
        muse_wifi_scan();
        show_dyn(VIEW_WIFI, 0);
        return;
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

/* Up and Down on the face open the talk so far at its end; there, they turn its pages, and Down past the end
 * closes it. */
static void history_key(muse_menu_key_t key)
{
    const int step = VISIBLE_ROWS - 1;   /* a line of the page before stays */
    if (s_view == VIEW_CLOSED) {
        s_hist_version = muse_tui_log_version();
        s_hist_n = muse_tui_log_lines(s_hist_at, HIST_LINES, HIST_W);
        s_hist_top = s_hist_n > VISIBLE_ROWS ? s_hist_n - VISIBLE_ROWS : 0;
        s_hist_mode = muse_state_mode(NULL);
        s_clear = true;
        ESP_LOGI(TAG, "review: %d lines", s_hist_n);
        show(VIEW_HISTORY);
        return;
    }
    if (key == MUSE_MENU_UP && s_hist_top > 0) {
        s_hist_top = s_hist_top > step ? s_hist_top - step : 0;
    } else if (key == MUSE_MENU_DOWN && s_hist_top + VISIBLE_ROWS < s_hist_n) {
        s_hist_top = s_hist_top + step + VISIBLE_ROWS < s_hist_n ? s_hist_top + step : s_hist_n - VISIBLE_ROWS;
    } else if (key != MUSE_MENU_UP) {
        muse_menu_close();
        return;
    }
    draw();
}

/* Only OK confirms a reset or a power-off; Up and Down never do. */
static void handle(muse_menu_key_t key)
{
    /* The key held (MUSE_MENU_BACK): the menu from the face or from the review page, and out of the menu whole. */
    if (key == MUSE_MENU_BACK && s_view != VIEW_CLOSED && s_view != VIEW_HISTORY) {
        ESP_LOGI(TAG, "closed by the held key");
        muse_menu_close();
        return;
    }
    if ((s_view == VIEW_CLOSED && (key == MUSE_MENU_UP || key == MUSE_MENU_DOWN)) ||
        (s_view == VIEW_HISTORY && key != MUSE_MENU_BACK)) {
        history_key(key);
        return;
    }
    switch (s_view) {
    case VIEW_CLOSED:
    case VIEW_HISTORY:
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
    case VIEW_WIFI:
    case VIEW_PASS:
    case VIEW_CHARS:
    case VIEW_SAVED:
        if (key == MUSE_MENU_BACK) {
            show(VIEW_LIST);
        } else if ((key == MUSE_MENU_DOWN || key == MUSE_MENU_UP) && s_dyn_n) {
            s_dyn_sel = (s_dyn_sel + (key == MUSE_MENU_UP ? s_dyn_n - 1 : 1)) % s_dyn_n;
            draw();
        } else if (key == MUSE_MENU_SELECT) {
            dyn_select();
        }
        break;
    case VIEW_JOIN:
        show_dyn(VIEW_WIFI, 0);
        break;
    case VIEW_FORGET:
        if (key == MUSE_MENU_SELECT) {
            ESP_LOGI(TAG, "forgetting a network");
            muse_wifi_forget(s_ssid);
        }
        show_dyn(VIEW_WIFI, 0);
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

bool muse_tui_menu_showing(void)
{
    return s_view != VIEW_CLOSED;
}

bool muse_tui_menu_reviewing(void)
{
    return s_view == VIEW_HISTORY;
}

void muse_tui_menu_init(void)
{
    s_keys = xQueueCreate(8, sizeof(uint8_t));
    nvs_handle_t h;
    if (nvs_open("muse_tui", NVS_READONLY, &h) == ESP_OK) {
        uint8_t on = 0;
        nvs_get_u8(h, "handsfree", &on);
        s_handsfree = on > 2 ? 1 : on;
        nvs_close(h);
    }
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
    /* More was said, or the gadget listens, thinks or speaks now: back to the face, where that shows. */
    if (s_view == VIEW_HISTORY && (muse_tui_log_version() != s_hist_version || muse_state_mode(NULL) != s_hist_mode)) {
        muse_menu_close();
    }
    bool typing = s_view == VIEW_PASS || s_view == VIEW_CHARS || s_view == VIEW_WIFI || s_view == VIEW_JOIN ||
                  s_view == VIEW_SAVED;
    if (s_view != VIEW_CLOSED && now_us - s_last_key_us > (typing ? IDLE_TYPING_US : IDLE_CLOSE_US)) {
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
    memset(s_pass, 0, sizeof(s_pass));   /* a password half typed isn't kept */
}
