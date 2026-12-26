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
 * going on (nothing when all is well), three lines of caption and a hint for the buttons. This file gathers what to
 * show and owns the panel; muse_tui_draw.c draws it.
 *
 * - Nothing is kept of the screen but a hash per line: a line is drawn again, whole, when what it shows changes. Each
 *   goes to the panel a TUI_BAND_ROWS strip at a time from the one strip buffer, and waits for its transfer.
 * - Link's setup prompt and a pairing code take the caption's lines. The prompt arms once its lines are on the panel.
 * - Asleep, the backlight is off and the panel sleeps; nothing is drawn until it wakes, then everything is.
 */
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_ble.h"
#include "muse_board.h"
#include "muse_chat.h"
#include "muse_console.h"
#include "muse_input.h"
#include "muse_link.h"
#include "muse_mem.h"
#include "muse_menu.h"
#include "muse_settings.h"
#include "muse_state.h"
#include "muse_tui.h"
#include "muse_tui_priv.h"
#include "muse_ui.h"
#include "muse_voice.h"
#include "muse_wifi.h"

static const char *TAG = "muse_tui";

#define TICK_MS 100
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

    /* Link's setup prompt, a phone's pairing code, or the caption. */
    bool confirm = !b.passkey && muse_link_state() == MUSE_LINK_CONFIRM;
    s_card = confirm || b.passkey;
    if (confirm) {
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
            f.caption = caption;
        }
    }

    /* What the buttons do now. */
    f.hint = paired ? "" : b.name;   /* not set up yet: the name a phone looks for */
    if (muse_tui_text_width(f.hint) > TUI_W - 2 * TUI_MARGIN && strrchr(f.hint, '-')) {
        f.hint = strrchr(f.hint, '-');   /* too long for the line: the end of it, which tells this one from others */
    }
    if (s_card) {
        f.hint = "";
    } else if (call) {
        f.hint = view == MUSE_VOICE_VIEW_LISTENING ? TUI_T("Release to send", "放開送出")
               : view == MUSE_VOICE_VIEW_THINKING || view == MUSE_VOICE_VIEW_SPEAKING || view == MUSE_VOICE_VIEW_WORKING
                     ? TUI_T("Hold:cut in 2x:end", "按住打斷 連按掛斷")
               : view == MUSE_VOICE_VIEW_ENDING || view == MUSE_VOICE_VIEW_CONNECTING ? ""
               : TUI_T("Hold:talk  2x:end", "按住說話 連按掛斷");
    } else if (paired && mode == MUSE_MODE_IDLE && online) {
#if CONFIG_MUSE_CALL_DOUBLE_PRESS
        f.hint = TUI_T("Hold:talk  2x:call", "按住說話 連按通話");
#else
        f.hint = TUI_T("Hold OK: talk", "按住 OK 說話");
#endif
    } else if (mode == MUSE_MODE_LISTENING) {
        f.hint = TUI_T("Release to send", "放開送出");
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
        ulTaskNotifyTake(pdTRUE, atomic_load(&s_paused) ? portMAX_DELAY : pdMS_TO_TICKS(atomic_load(&s_dark) ? 200 : TICK_MS));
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

        /* A prompt or a pairing code shows over the menu: the menu goes. */
        if (menu && (muse_link_state() == MUSE_LINK_CONFIRM || muse_voice_in_call())) {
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
    muse_tui_menu_init();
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
