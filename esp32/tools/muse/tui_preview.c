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

/* The text-mode UI's face in a row of its states, drawn by the firmware's own muse_tui_draw.c and written out as one
 * PPM picture (tui_preview.sh builds and runs this): what the panel would show, without a panel. */
#include <stdio.h>
#include <string.h>

#include "muse_tui_priv.h"

#define GAP 12
static uint16_t s_strip[TUI_W * TUI_BAND_ROWS];
static unsigned char *s_img;
static int s_cols, s_col;

void muse_tui_band_send(int y, int rows)
{
    for (int r = 0; r < rows && y + r < TUI_H; r++) {
        for (int x = 0; x < TUI_W; x++) {
            uint16_t v = __builtin_bswap16(s_strip[r * TUI_W + x]);
            unsigned char *px = s_img + ((size_t)(y + r) * (s_cols * (TUI_W + GAP)) + s_col * (TUI_W + GAP) + x) * 3;
            px[0] = (unsigned char)((v >> 11) * 255 / 31);
            px[1] = (unsigned char)(((v >> 5) & 63) * 255 / 63);
            px[2] = (unsigned char)((v & 31) * 255 / 31);
        }
    }
}

#define BASE .wifi_bars = 3, .battery_pct = 82, .call_secs = -1, .meter = -1, .label = "", .caption = ""
#define CLOCK .info = "12/27 週日 14:35", .info_dim = true

int main(int argc, char **argv)
{
    /* A second argument: a file of the look's script (muse_tui_skin.h), run first. */
    if (argc > 2) {
        static char script[8192], err[96];
        FILE *in = fopen(argv[2], "rb");
        size_t got = in ? fread(script, 1, sizeof(script) - 1, in) : 0;
        script[got] = '\0';
        if (!in || !muse_tui_skin_apply(script, err, sizeof(err))) {
            fprintf(stderr, "script: %s\n", in ? err : "can't read it");
            return 1;
        }
        fclose(in);
        static char said[2048];
        muse_tui_skin_describe(said, sizeof(said), 0);
        fputs(said, stderr);
    }
    const muse_tui_face_t FACES[] = {
        { BASE, .pet = TUI_PET_IDLE, .bob = true, .color = TUI_ACCENT, .alarm = true, CLOCK },
        { BASE, .pet = TUI_PET_LISTEN_A, .color = TUI_GREEN, .meter = 9, CLOCK },
        { BASE, .pet = TUI_PET_THINK_A, .color = TUI_YELLOW, .label = ". . ." },
        { BASE, .pet = TUI_PET_SPEAK_A, .color = TUI_BLUE, .caption = "我用 Claude Code 把 FoloToy 改成 Muse gadget，效果不錯。" },
        { BASE, .pet = TUI_PET_HAPPY, .color = TUI_ACCENT, .caption = "好的！", .info = "下午三點 牙醫" },
        { BASE, .wifi_bars = 4, .battery_pct = 24, .call_secs = 83, .pet = TUI_PET_SPEAK_B, .color = TUI_BLUE,
          .caption = "今天天氣晴，氣溫二十五度。",
          .info = "台北 晴 25°C · 下午三點牙醫回診 · 記得帶健保卡", .info_x = 70 },
        { BASE, .call_secs = 2, .pet = TUI_PET_EGG, .color = TUI_ACCENT, .label = "撥號中" },
        { BASE, .wifi_bars = -1, .wifi_busy = true, .beat = 2, .battery_pct = 9, .pet = TUI_PET_BYE, .color = TUI_ACCENT,
          .label = "重新連線中" },
        { BASE, .wifi_bars = -1, .battery_pct = -1, .usb = true, .ble = true, .pet = TUI_PET_BYE, .color = TUI_ACCENT,
          .label = "請設定 Wi-Fi", .info = "-F53B5C", .info_dim = true },
        { BASE, .alarm = true, .pet = TUI_PET_HAPPY, .bob = true, .color = TUI_YELLOW,
          .card = { "鬧鐘", "牙醫回診", "按任一鍵關閉" } },
        { BASE, .ble = true, .charging = true, .pet = TUI_PET_IDLE, .color = TUI_ACCENT,
          .card = { "配對碼", "482913", "請在手機上輸入" } },
    };
    const int n = (int)(sizeof(FACES) / sizeof(FACES[0]));
    static unsigned char img[(size_t)TUI_H * 12 * (TUI_W + GAP) * 3];
    memset(img, 0x80, sizeof(img));
    s_img = img;
    s_cols = n;
    muse_tui_band = s_strip;
    for (s_col = 0; s_col < n; s_col++) {
        muse_tui_face_invalidate();
        muse_tui_fill(0, TUI_H, TUI_BLACK);
        muse_tui_face_draw(&FACES[s_col]);
    }
    FILE *out = fopen(argc > 1 ? argv[1] : "tui_preview.ppm", "wb");
    if (!out) {
        return 1;
    }
    fprintf(out, "P6\n%d %d\n255\n", n * (TUI_W + GAP), TUI_H);
    fwrite(img, 1, (size_t)TUI_H * n * (TUI_W + GAP) * 3, out);
    fclose(out);
    return 0;
}
