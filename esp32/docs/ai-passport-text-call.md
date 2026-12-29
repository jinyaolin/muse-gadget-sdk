<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# FoloToy AI Passport:文字介面與即時通話(`passport-call` 分支)

這個分支讓 FoloToy AI Passport 可以和 Muse **即時通話**,並把畫面換成一套
省記憶體的**文字模式介面**。這塊板子是 ESP32-C3:單核心 160 MHz、沒有浮點
運算器、沒有 PSRAM,可用記憶體約 321 KB。上游的即時通話要求 PSRAM,這裡的
改動就是為了在沒有 PSRAM 的板子上跑起來。

其餘板子、Linux 版 SDK、配對流程都和上游相同,請看
[`esp32/README.md`](../README.md)。

## 和上游的差別

| 項目 | 上游 | 這個分支 |
|------|------|----------|
| 即時通話 | 需要 PSRAM,這塊板子不能用 | 走 Home Link 的連線,緩衝縮到內部記憶體放得下 |
| 畫面 | LVGL(約佔 48 KB 內部記憶體) | 直接畫到螢幕的文字介面,省下的記憶體給通話 |
| 中文字 | Unifont 16 點 | Noto Sans TC 24 點(Big5 常用 5401 字),Unifont 當後備 |
| 介面語言 | 英文 | 繁體中文(可編回英文) |

## 功能

- **按住說話**:按住 OK 說話,放開送出,Muse 用語音加字幕回覆。
- **即時通話**:連按兩下 OK 進入通話,再連按兩下掛斷。安靜 180 秒會自動掛斷。
  - *按住說*(預設):通話中按住 OK 才收音,可以隨時打斷 Muse。
  - *免持*:不用按鍵,說完自動換 Muse 回答。
  - *免持降噪*:免持加上噪音閘,給吵的地方用。Muse 是靠「聲音安靜下來」判斷一句講完,
    環境吵就一直等;噪音閘把不是你聲音的部分改送成靜音。選單「通話」循環切換三種模式。
- **資訊列**:畫面最下面一行,平常顯示日期時間;Muse 可以寫入一段文字
  (`display.info`),太長時以跑馬燈捲動。
- **通知**:Muse 可以在畫面上跳出一則訊息(`display.notify`)。
- **鬧鐘**:Muse 可以設定、列出、取消鬧鐘(`alarm.set` / `alarm.list` /
  `alarm.cancel`,最多 6 個,存在裝置上)。時間到會響鈴最多 60 秒,按任一鍵停止。
- **閒置自動關機**:沒有人操作(沒按鍵、沒講話、Muse 沒通知)超過設定時間就關機
  (選單「自動關機」:永不 / 30 分 / 1 小時 / 2 小時,預設 30 分),按任一鍵開機。
  關機是深度睡眠,耗電趨近於零。關機期間會自己醒來:
  - **鬧鐘**:在鬧鐘時間前一點醒來(提早 2% 加 15 秒,因為睡眠時的時鐘會飄),準時響。
    手動關機也一樣會為鬧鐘醒來。
  - **心跳**:自動關機時,到下一次心跳時間醒來、連網、送出心跳;沒人碰的話 90 秒後再關機。
    手動關機不會為心跳醒來。
  - 接著電腦 USB 時不會自動關機;20 分鐘內有鬧鐘時也不會。
- **心跳**:每隔一段時間(15 分鐘到 4 小時)主動問 Muse 有沒有要通知主人的事。
- **裝置上切換 Wi-Fi**:掃描附近網路、用三個按鍵輸入密碼、在已存的網路之間切換。
- **回看對話**:上下鍵翻看先前說過的話,一頁 9 行。
- **電子雞**:畫面中間的像素角色,隨聆聽、思考、說話等狀態變化。
- **Muse 自己設計電子雞**(`pet.script` / `pet.look`):Muse 可以重畫電子雞的每個表情
  (16×16 點陣,用 `.` 和 `#` 畫 16 行)、改整個畫面的 9 個顏色、設定事件發生時的反應
  (來電、掛斷、鬧鐘、通知、充電、低電量、整點、醒來、閒置…播哪兩格、幾秒、什麼顏色、
  底下顯示什麼字)。腳本語法見 `tui/muse_tui_skin.h`,Muse 用 `pet.look` 加 `help` 可以
  自己讀到。`pet.look` 回傳「文字版畫面」(電子雞點陣、顏色、每一行的文字),讓 Muse
  檢查成果。設計存在裝置上,重開機還在;對 Muse 說「把電子雞還原」(腳本 `reset`)即可復原。
  - 記憶體:沒改過外觀時不佔用;改過後約 0.85 KB。
  - 在電腦上預覽一份腳本:`sh tools/muse/tui_preview.sh out.ppm look.txt`。
  - 序列埠:`>pet=敘述`、`>pet=?`(印出文字版畫面)、`>play=事件`。

## 編譯與燒錄

需要 ESP-IDF v6.0.3,以及放在 `~/.config/muse-gadgets/sdkconfig.sdk_token`
的 SDK token(取得方式見 [`esp32/README.md`](../README.md))。

```bash
cd esp32
. ~/esp/esp-idf-v6.0.3/export.sh
idf.py -B build-muse-ai-passport-text-call -DIDF_TARGET=esp32c3 \
  -DSDKCONFIG=build-muse-ai-passport-text-call/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-ai-passport;devices/sdkconfig.muse-ai-passport-text;devices/sdkconfig.muse-ai-passport-text-call;$HOME/.config/muse-gadgets/sdkconfig.sdk_token" build
```

只更新應用程式、保留配對與設定:

```bash
python -m esptool --chip esp32c3 -p /dev/cu.usbmodem1101 -b 460800 \
  write-flash 0x20000 build-muse-ai-passport-text-call/muse-gadget.bin
```

第一次燒錄請用 `idf.py -B build-muse-ai-passport-text-call flash`
(連同開機程式與分割表)。

設定檔是一層一層疊上去的:

| 檔案 | 作用 |
|------|------|
| `devices/sdkconfig.muse-ai-passport` | 板子本身(上游) |
| `devices/sdkconfig.muse-ai-passport-text` | 文字介面、繁中、時區 |
| `devices/sdkconfig.muse-ai-passport-text-call` | 即時通話、硬體 AES、喇叭增益 |

只要文字介面、不要通話,就不要疊最後一個檔案。時區在
`CONFIG_MUSE_UI_TEXT_TZ`(預設 `CST-8`,台灣時間)。

> 建置目錄已經存在時,新加的 Kconfig 選項不會自動套用預設值,要自己改
> `build-…/sdkconfig`,或刪掉建置目錄重來。

## 操作

| 動作 | 效果 |
|------|------|
| 按住 OK | 說話(通話中的按住說模式也是) |
| 連按兩下 OK | 開始通話/掛斷 |
| 按住下鍵約 0.6 秒 | 開啟選單;在選單中再按住一次就離開 |
| 短按上鍵或下鍵 | 開啟對話紀錄(最新一頁);上鍵看較舊、下鍵看較新,翻過最新一頁就離開 |
| 選單中短按上/下鍵 | 移到上一項/下一項 |
| 選單中按 OK | 選擇或切換 |
| 鬧鐘響時按任一鍵 | 停止響鈴 |

左上角的電源鍵直接控制硬體電源(按住約 0.5 秒開機、約 2 秒關機),沒有接到
晶片,韌體讀不到它,所以不能拿來當功能鍵。

對話紀錄保留最近約 2 KB 的文字(大約 600 多個中文字),你說的話和 Muse 的回覆
用不同顏色顯示。看紀錄時 OK 鍵照常可以說話;有新的對話進來會自動回到主畫面。
紀錄只放在記憶體,重開機後清空。

選單項目:音量、喇叭、亮度、麥克風增益、自動休眠、心跳、通話(按住說/免持)、
手機設定、Wi-Fi、狀態、重設配對、關閉螢幕、關機。

### 在裝置上連 Wi-Fi

選單 → Wi-Fi:

- **已存的網路**:選它 → 連到這個網路/重新輸入密碼/忘記這個網路。
- **掃到的新網路**:選它 → 輸入密碼。先選字元組,再選字;清單最上面有
  「完成並連線」、「刪除一字」、「取消」。密碼至少 8 個字。

## 在電腦上預覽畫面

畫面的繪圖程式和硬體無關,可以直接在電腦上編譯,不需要 ESP-IDF 或板子:

```bash
esp32/tools/muse/tui_preview.sh out.ppm
```

會把各個狀態(待機、聆聽、思考、說話、通話、鬧鐘…)畫成一張圖。選單頁面
目前不在預覽範圍內。

重新產生 24 點字型:`esp32/tools/muse/gen_tui_font.sh`(固定版本的
Noto Sans TC,需要 `npx`)。

## 程式位置

| 路徑(`esp32/components/muse/`) | 內容 |
|------|------|
| `tui/muse_tui.c` | 收集狀態、決定畫面內容 |
| `tui/muse_tui_draw.c` | 繪圖(和硬體無關,預覽工具共用) |
| `tui/muse_tui_menu.c` | 選單、Wi-Fi 頁面、密碼輸入 |
| `tui/muse_nudge.c` | 鬧鐘、通知、心跳 |
| `tui/muse_tui_log.c` | 對話紀錄(固定 2 KB) |
| `tui/muse_tui_skin.c` | 電子雞外觀:點陣、色盤、事件規則、腳本解析(電腦預覽工具也編它) |
| `tui/muse_tui_font_24.c` | 產生出來的 24 點字型 |
| `muse_call_link.c` | 通話在 Home Link 連線上的收送與播放緩衝 |
| `muse_voice_call.cpp` | 通話流程、字幕分頁 |

Muse 可以呼叫的裝置指令註冊在 `main/noise_control.cpp`,處理在 `main/app.c`。

## 已知限制

- **免持模式不能打斷**:Muse 說話時麥克風是關的,要打斷請用按住說模式。
- **按住說模式要說完就放開**:按著不放時 Muse 已開始回答的話,回覆的開頭會遺失。
- **網路停頓會掉一點聲音**:播放緩衝只有約 0.25 秒,記憶體放不下更大的。
  實測 11 分鐘通話約掉 0.8 秒,集中在一次網路停頓。
- **網路卡住時通話不會斷,但會漏聲音**(`muse_call_link.c`):
  - *上行*:送不出去的麥克風聲音直接丟掉,通話保留;連續 20 秒都送不出去才算斷線。
  - *下行*:卡住後湧進來的過期聲音,落後 1.5 秒以內照播(晚一點,在 Muse 停頓時追回);
    超過 1.5 秒就整段丟到追上現在為止,字幕不受影響。
  - 追趕不是瞬間的:過期的封包仍要逐包解密,只能以約 1.5 倍速追。實測卡 3 秒後
    再安靜約 5 秒才回到即時,卡 6 秒約 11 秒。
  - 測試:序列埠指令 `>stall=毫秒` 讓連線停止收送,模擬網路卡住。
- **通話很吃處理器**:伺服器連靜音都持續傳送(約每秒 75 KB),加解密與 Wi-Fi
  佔掉大部分運算,通話中閒置約 15–18%。
- **噪音閘要你的聲音比環境大 9 dB 以上才會開**(`muse_voice.c` 的 `call_noise_gate`):
  離麥克風太遠或環境太吵時,你的話會被當成噪音擋掉。通話從安靜處開始再走到吵的地方,
  要幾秒(每秒 2 dB)才學到新的背景音量。實驗室只驗證過不妨礙正常對話,戶外效果未測。
- **電池放到完全沒電後,電量計會被重置**:CW2017 由電池供電,斷電後回到休眠、設定檔消失,
  讀數變成 0 mV / 0%(看起來像充不進電)。韌體每次開機會檢查並重寫設定檔
  (`board_ai_passport.c` 的 `gauge_setup`),重開機一次就恢復。韌體讀不到是否正在充電,
  畫面不會顯示充電中。
- **`pet.look` 不是真的截圖**:這塊板子沒有畫面緩衝區(一次只畫 4 行),傳圖片要 JPEG
  編碼器和 25 KB 以上的暫存,所以回傳的是文字描述。電子雞只有單色(一個狀態一個顏色)。
- **心跳會出現在 Muse 的主要對話裡**,也會消耗額度。
- **關機(深度睡眠)時鬧鐘會自己開機來響**;但用左上角實體電源鍵斷電後就不會了。
  錯過不到一小時的鬧鐘,開機後會補響。
- **接充電器時也會自動關機**:板子分不出充電器和電池(只認得出電腦的 USB),充電不受影響。
- **閒置省電有限**:螢幕暗掉 2 分鐘後會關 Wi-Fi,但處理器不降速、擴大機不斷電,所以才需要自動關機。
- **資訊列的文字重開機後會消失。**
- 只在 FoloToy AI Passport(ESP32-C3 rev v1.1,8 MB flash)上測過。
