/*
 * A measurement, not a feature (CONFIG_MUSE_CALL_PROBE): places a realtime
 * voice call on Home Link's own session, asks Muse to greet first, sends no
 * microphone audio, and logs what comes back: the HTTP status, each frame's
 * size, the longest line, and how fast reply audio arrives compared with how
 * fast it plays. After PROBE_S it ends the call. Console: >callprobe=1
 *
 * It answers three questions before a call is ported to boards without PSRAM:
 * does the VM admit a call on Link's session; how big are the lines; how much
 * faster than real time does the audio come.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "muse_link.h"

static const char *TAG = "call_probe";

#define PROBE_S 12
#define SHOW_LINES 14
#define SHOW_CHARS 150

const char *muse_chat_node_id(void);

static int64_t s_media, s_end;
static int64_t s_t0, s_first_audio_us, s_last_us;
static volatile bool s_running;
static int s_status, s_end_status;
static size_t s_frames, s_bytes, s_max_frame, s_lines, s_line_len, s_max_line, s_audio_b64;
static size_t s_shown, s_head_len, s_min_heap;
static char s_head[SHOW_CHARS + 1];
static bool s_audio_line;
static char s_end_ans[160];
static size_t s_end_ans_len;

static void line_done(void)
{
    s_lines++;
    if (s_line_len > s_max_line) {
        s_max_line = s_line_len;
    }
    s_head[s_head_len] = '\0';
    s_audio_line = strstr(s_head, "audio") != NULL && s_line_len > 400;
    if (s_audio_line) {
        s_audio_b64 += s_line_len;
        if (!s_first_audio_us) {
            s_first_audio_us = esp_timer_get_time();
        }
        s_last_us = esp_timer_get_time();
    }
    if (s_shown < SHOW_LINES && (!s_audio_line || s_shown < 4)) {
        s_shown++;
        ESP_LOGI(TAG, "line %u (%u B): %s", (unsigned)s_lines, (unsigned)s_line_len, s_head);
    }
    s_line_len = 0;
    s_head_len = 0;
}

static void on_media(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    (void)ctx;
    if (status && !s_status) {
        s_status = status;
        ESP_LOGI(TAG, "realtime: HTTP %d after %d ms", status, (int)((esp_timer_get_time() - s_t0) / 1000));
    }
    if (len) {
        s_frames++;
        s_bytes += len;
        if (len > s_max_frame) {
            s_max_frame = len;
        }
        for (size_t i = 0; i < len; i++) {
            if (data[i] == '\n') {
                line_done();
            } else {
                if (s_head_len < SHOW_CHARS) {
                    s_head[s_head_len++] = (char)data[i];
                }
                s_line_len++;
            }
        }
    }
    size_t heap = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (!s_min_heap || heap < s_min_heap) {
        s_min_heap = heap;
    }
    if (end || status < 0) {
        if (s_line_len) {
            s_head[s_head_len] = '\0';
            ESP_LOGI(TAG, "unfinished line (%u B): %s", (unsigned)s_line_len, s_head);
        }
        ESP_LOGI(TAG, "realtime stream %s (status %d)", end ? "ended" : "died", status);
    }
}

static void on_end(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    (void)ctx;
    (void)end;
    if (status) {
        s_end_status = status;
    }
    if (len && s_end_ans_len + len < sizeof(s_end_ans)) {
        memcpy(s_end_ans + s_end_ans_len, data, len);
        s_end_ans_len += len;
    }
}

static void rfc3339(time_t t, char out[25])
{
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(out, 25, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

static void probe_task(void *arg)
{
    (void)arg;
    uint8_t r[16];
    esp_fill_random(r, sizeof(r));
    r[6] = (r[6] & 0x0f) | 0x40;
    r[8] = (r[8] & 0x3f) | 0x80;
    char id[37];
    snprintf(id, sizeof(id), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2],
             r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    char path[80], req_id[40], body[420];
    snprintf(path, sizeof(path), "/voice/realtime?call_id=%s", id);
    snprintf(req_id, sizeof(req_id), "probe-%08" PRIx32, esp_random());
    int n = snprintf(body, sizeof(body),
                     "{\"type\":\"hatch.voice.call.start\",\"call_id\":\"%s\",\"call_media_type\":\"audio\","
                     "\"device_id\":\"%s\",\"proactive_greeting_enabled\":true}\n"
                     "{\"type\":\"hatch.voice.capability.offer\",\"end_call_stop\":1}\n",
                     id, muse_chat_node_id());
    const char *headers[] = { "x-request-id", req_id, "x-app-id", "hatch-web",
                              "Content-Type", "application/x-ndjson; charset=utf-8",
                              "Accept", "application/x-ndjson", NULL };
    s_status = s_end_status = 0;
    s_frames = s_bytes = s_max_frame = s_lines = s_line_len = s_max_line = s_audio_b64 = 0;
    s_shown = s_head_len = s_min_heap = s_end_ans_len = 0;
    s_first_audio_us = s_last_us = 0;
    time_t started = time(NULL);
    s_t0 = esp_timer_get_time();
    ESP_LOGI(TAG, "placing call %s on Link's session; free %u, largest %u", id,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    s_media = muse_link_req_open("POST", path, headers, false, on_media, NULL);
    if (!s_media) {
        ESP_LOGW(TAG, "Link's session is not up: no call placed");
        s_running = false;
        vTaskDelete(NULL);
    }
    bool sent = muse_link_req_send(s_media, body, (size_t)n, false, 3000);
    ESP_LOGI(TAG, "admission %s (%d B)", sent ? "sent" : "NOT sent", n);
    for (int s = 1; s <= PROBE_S; s++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        /* 24 kHz PCM16 as base64: 64000 characters play for one second. */
        ESP_LOGI(TAG, "t=%2ds frames %u, %u B, lines %u, max frame %u, max line %u, audio %u.%u s arrived, min heap %u",
                 s, (unsigned)s_frames, (unsigned)s_bytes, (unsigned)s_lines, (unsigned)s_max_frame,
                 (unsigned)s_max_line, (unsigned)(s_audio_b64 / 64000), (unsigned)(s_audio_b64 % 64000 / 6400),
                 (unsigned)s_min_heap);
    }
    if (s_first_audio_us && s_last_us > s_first_audio_us) {
        int ms = (int)((s_last_us - s_first_audio_us) / 1000);
        int play_ms = (int)(s_audio_b64 * 1000ULL / 64000);
        ESP_LOGI(TAG, "audio: %d ms of sound arrived within %d ms (%d%% of real time)", play_ms, ms,
                 ms ? play_ms * 100 / ms : 0);
    }
    muse_link_req_cancel(s_media);
    s_media = 0;
    char s_at[25], e_at[25];
    rfc3339(started, s_at);
    rfc3339(time(NULL) > started ? time(NULL) : started + 1, e_at);
    n = snprintf(body, sizeof(body), "{\"call_id\":\"%s\",\"call_started_at\":\"%s\",\"call_ended_at\":\"%s\"}", id, s_at,
                 e_at);
    const char *end_headers[] = { "x-request-id", req_id, "x-app-id", "hatch-web", "Content-Type", "application/json",
                                  "Accept", "application/json", NULL };
    s_end = muse_link_req_open("POST", "/voice/end-call", end_headers, false, on_end, NULL);
    if (s_end) {
        muse_link_req_send(s_end, body, (size_t)n, true, 3000);
        for (int i = 0; i < 50 && !s_end_status; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        s_end_ans[s_end_ans_len] = '\0';
        ESP_LOGI(TAG, "end-call: HTTP %d %s", s_end_status, s_end_ans);
        muse_link_req_cancel(s_end);
    } else {
        ESP_LOGW(TAG, "end-call not sent: session down");
    }
    ESP_LOGI(TAG, "probe done (clock %s)", s_at);
    s_running = false;
    vTaskDelete(NULL);
}

void muse_call_probe(void)
{
    if (s_running) {
        return;
    }
    s_running = true;
    if (xTaskCreate(probe_task, "call_probe", 4096, NULL, 4, NULL) != pdPASS) {
        s_running = false;
        ESP_LOGW(TAG, "no memory for the probe task");
    }
}
