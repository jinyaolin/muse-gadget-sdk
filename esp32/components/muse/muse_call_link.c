/*
 * A realtime voice call's streams on Home Link's own session, for boards with no PSRAM for a voice session
 * (CONFIG_MUSE_REALTIME_VOICE_LINK; the AI Passport). muse_voice_call.cpp is the call; it asks a "session" for two
 * POST streams (muse_voice_call_priv.h), which on PSRAM boards is muse_chat_session.cpp. Here they are requests on
 * Link's session (muse_link_req_*), as muse_chat_link.c's are.
 *
 * Link's session task brings the reply frames (on_frame) and only queues them; a small task of this file's is the
 * call's "session task": it hands the queued frames to the call and polls it (uplink audio, timers, the end-call),
 * under muse_voice_call_side_lock(), which the voice task takes for the buffers.
 *
 * The VM takes a call only on a connection that named an app at its upgrade: CONFIG_HOMEHUB_NOISE_APP_ID must be set
 * (400 voice_app_id_required otherwise).
 *
 * A PSRAM board leaves the socket unread while the call's reply buffer is full (reads_held). Here the frames wait in
 * a small queue instead, and audio that finds no room there within 20 ms is dropped, a frame at a time. It comes at
 * about real time, so that happens when the speaker is not being read (the button is held), when that audio would
 * not be played either.
 *
 * The task runs only around calls: muse_session_call_wake() starts it and it leaves once nothing is open and the
 * buffers are back, so its stack is not held from Link's session between calls. While a call holds its buffers,
 * muse_chat_link's text-reply buffers are given up (muse_chat_link_suspend, from muse_voice_call.cpp).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "muse_chat.h"
#include "muse_chat_priv.h"
#include "muse_link.h"
#include "muse_voice_call_priv.h"

static const char *TAG = "muse_call_link";

#define TASK_STACK 5632               /* 4096 left 20 bytes (2026-12-26) */
#define POLL_BUSY_MS 10
#define POLL_IDLE_MS 200
#define LEAVE_AFTER_MS 3000        /* idle this long with the buffers back: the task goes */
#define SEND_WAIT_MS 1000              /* 200 refused a send at a moment's stall, 25 s into a call (2026-12-26) */
#define STATS_EVERY_MS 5000         /* the call's line in the log while it holds its buffers */
#define ROOM_WAIT_MS 5
#define ROOM_WAITS 4               /* per frame: 20 ms for the speaker to catch up, then the audio is dropped */
/* Muse's stream never pauses: while it says nothing it still sends 25 frames a second of audio that is all zeros
 * (3 KB each, base64's 'A' from end to end). A board with a quarter second of playback buffer has two uses for
 * knowing them:
 * - one that finds audio still queued is dropped at once: after a stall, or a reply that came faster than it plays,
 *   that is how the speaker catches up, on silence rather than on words;
 * - of those that find the queue empty only one in SILENCE_KEEP goes on (the stream still has its beat): decoding
 *   the rest was most of the call task's work while Muse listened.
 * A frame that isn't silence waits longer for its room, since the silence after it wins the time back. */
#define SILENCE_KEEP 5
#define SPEECH_WAITS 30            /* per frame of sound: 150 ms */
#define SPEECH_DEBT_MS 1500        /* ...unless waits have added up to this much in SPEECH_DEBT_WINDOW_US */
#define SPEECH_DEBT_WINDOW_US 5000000LL
/* Audio that is late is dropped rather than played late. The stream is its own clock: a frame of audio (silence
 * included) every FRAME_US, so the n-th is due FRAME_US * n after the first, taking the earliest any frame has been
 * against that as "on time". After a stall on the network the frames it held back come all at once: one that is over
 * STALE_ENTER_US late and came right behind another (BURST_GAP_US: more are waiting behind it) is dropped at once, and
 * so are those after it until they are within STALE_LEAVE_US (or come no faster than they play), so the reply is back at what Muse says now, with one
 * gap, instead of running behind for the rest of it (or losing every other frame while it caught up: 2026-12-28).
 * Frames that come late but evenly are never dropped for it: nothing waits behind them to catch up to. */
#define FRAME_US 40000
/* Catching up is not free: a held-back frame still has to come through TLS and Noise, 25 ms each here, so the
 * stream is only gained on at 1.5 times its pace, in silence (2.5 s behind took 3.9 s, 6 s took 11.4 s). Less than
 * this late is played late instead: SPEECH_DEBT_MS lets it, and the silence after the reply wins it back. */
#define STALE_ENTER_US 1500000
#define STALE_LEAVE_US 100000
/* This chip takes a held-back frame in about 23 ms (TLS and Noise, both in software): "right behind another" is
 * anything sooner than most of a frame's time. */
#define BURST_GAP_US 34000
/* The held-back frames come in batches with pauses between (6 s of them took 4.5 s and 20 batches): a pause is not
 * the end of them, and what comes after it is as late. Only a second of frames that each came a frame's time after
 * the last means nothing waits behind them: then this is as near to now as the stream gets, and is "on time" from
 * here on. (Three such frames were taken for it once: the reply stayed 2.4 s late.) */
#define STALE_SLOW_FRAMES 25
/* The uplink, while the network takes none of it: the mic's audio is dropped, an append at a time, and the call goes
 * on (a stall of 1.2 s used to end it: the send waited SEND_WAIT_MS under the call's lock and was a failed send).
 * Only this long without one append going is a lost connection. */
#define UPLINK_FIRST_WAIT_MS 60    /* the first refused append waits this long; while stalled, none waits */
#define UPLINK_DEAD_MS 20000

/* The media stream and the end-call (or an earlier call's cleanup end-call): three at most at once. */
#define SLOTS 3
typedef struct {
    int64_t id;       /* 0: free */
    uint32_t gen;     /* frames of an earlier stream in this slot are dropped */
    int status;
    bool head;
} slot_t;

static slot_t s_slot[SLOTS];
static TaskHandle_t s_task;
static SemaphoreHandle_t s_task_lock;
static bool s_was_up;

static slot_t *slot_of(int64_t id)
{
    for (int i = 0; i < SLOTS; i++) {
        if (id && s_slot[i].id == id) {
            return &s_slot[i];
        }
    }
    return NULL;
}

/*
 * Reply frames wait here between Link's session task, which brings them, and the call task, which hands them to the
 * call. The session task must not wait for the call's side lock: the call task holds it while a send waits for the
 * session task to take what is queued, and each waited out the other (every call ended "send failed" 0.2 s after it
 * went live, 2026-12-26). A frame goes in as pieces of MUSE_SESSION_FRAME_MAX, each behind a piece_t.
 */
#define RX_FIFO_BYTES 6144
typedef struct {
    uint32_t token;   /* slot and its generation */
    int16_t status;
    uint8_t end;
    uint8_t first;    /* the first piece of a frame (its status is the frame's) */
} piece_t;
#define PIECE_MAX (sizeof(piece_t) + MUSE_SESSION_FRAME_MAX)

static MessageBufferHandle_t s_rx;      /* while the call task runs */
static uint8_t *s_piece;                /* the call task's, PIECE_MAX */
static uint32_t s_dropped_frames;
static uint32_t s_skipped_silence;   /* silent frames not queued (no loss: the speaker plays silence anyway) */
static uint32_t s_rx_bytes;            /* reply bytes handed to the call since the task started */
static uint32_t s_stale_frames;      /* audio dropped for being late (STALE_ENTER_US) */
static int32_t s_late_ms_max;        /* the latest a frame has been since the last stats line */
static struct {
    uint32_t token;   /* the stream this clock is of */
    uint32_t n;       /* audio frames so far */
    int64_t base_us;  /* the earliest a frame has come, against FRAME_US * n */
    int64_t last_us;
    bool stale;
    uint8_t slow;     /* while stale: frames in a row that came no faster than they play */
    uint32_t run;     /* frames dropped in this run of stale ones */
} s_clk;
static int64_t s_up_stalled_us;      /* since when no append has gone (0: the uplink moves) */
static uint32_t s_up_dropped;        /* appends dropped in this stall; s_up_dropped_all: since the task started */
static uint32_t s_up_dropped_all;

/* Link's session task. */
static void on_frame(void *ctx, int status, const uint8_t *data, size_t len, bool end)
{
    MessageBufferHandle_t rx = s_rx;
    if (!rx) {
        return;   /* no call task: nothing is open */
    }
    size_t need = len + (len / 256 + 2) * (sizeof(piece_t) + sizeof(size_t));   /* messages of 256 bytes of data */
    /* Audio that finds no room is dropped a whole frame at a time (a frame is a line, so the lines stay whole); a
     * frame that carries the status or the end waits for its room. */
    bool must = status != 0 || end;
    int waits = ROOM_WAITS;
    if (!must && len > 1024) {
        {
            int64_t now = esp_timer_get_time();
            uint32_t token = (uint32_t)(uintptr_t)ctx;
            if (s_clk.token != token || !s_clk.last_us) {
                memset(&s_clk, 0, sizeof(s_clk));
                s_clk.token = token;
                s_clk.base_us = now;
            }
            int64_t at = now - (int64_t)s_clk.n++ * FRAME_US;
            bool burst = now - s_clk.last_us < BURST_GAP_US;
            s_clk.last_us = now;
            if (at < s_clk.base_us) {
                s_clk.base_us = at;
            }
            int64_t late = at - s_clk.base_us;
            if (late / 1000 > s_late_ms_max) {
                s_late_ms_max = (int32_t)(late / 1000);
            }
            if (!s_clk.stale) {
                if (burst && late > STALE_ENTER_US) {
                    s_clk.stale = true;
                    s_clk.slow = 0;
                    s_clk.run = 0;
                    ESP_LOGW(TAG, "reply audio is %d ms late: dropping it up to now", (int)(late / 1000));
                }
            } else if (late <= STALE_LEAVE_US) {
                s_clk.stale = false;
            } else if (burst) {
                s_clk.slow = 0;
            } else if (++s_clk.slow >= STALE_SLOW_FRAMES) {
                s_clk.stale = false;
                s_clk.base_us = at;
            }
            if (s_clk.stale) {
                s_clk.run++;
                s_stale_frames++;
                return;
            }
            if (s_clk.run) {
                ESP_LOGW(TAG, "reply audio is back at now: %u frames (%u ms) were dropped, %d ms late still",
                         (unsigned)s_clk.run, (unsigned)(s_clk.run * (FRAME_US / 1000)),
                         (int)((at - s_clk.base_us) / 1000));
                s_clk.run = 0;
            }
        }
        /* Silence: every one of 64 bytes across the frame's middle half is 'A'. */
        bool silent = true;
        for (size_t i = len / 4; silent && i < len - len / 4; i += len / 128) {
            silent = data[i] == 'A';
        }
        static uint8_t s_beat;
        if (silent) {
            bool queued = xMessageBufferSpacesAvailable(rx) < RX_FIFO_BYTES - 64;
            if (queued || ++s_beat % SILENCE_KEEP) {
                s_skipped_silence++;
                return;
            }
        } else {
            /* Sound waits for its room while the waits of late stay short of a debt no silence has paid off. */
            static int64_t s_debt_from_us;
            static uint32_t s_debt_ms;
            int64_t now = esp_timer_get_time();
            if (now - s_debt_from_us > SPEECH_DEBT_WINDOW_US) {
                s_debt_from_us = now;
                s_debt_ms = 0;
            }
            if (s_debt_ms < SPEECH_DEBT_MS) {
                waits = SPEECH_WAITS;
            }
            int before = 0;
            while (xMessageBufferSpacesAvailable(rx) < need && before < waits) {
                vTaskDelay(pdMS_TO_TICKS(ROOM_WAIT_MS));
                before++;
            }
            s_debt_ms += (uint32_t)before * ROOM_WAIT_MS;
            if (xMessageBufferSpacesAvailable(rx) < need) {
                s_dropped_frames++;
                return;
            }
        }
    }
    for (int waited = 0; xMessageBufferSpacesAvailable(rx) < need; waited++) {
        if (!must && waited >= waits) {
            s_dropped_frames++;
            return;
        }
        if (need > RX_FIFO_BYTES - 16 || waited > 400) {
            return;   /* (never fits, or the call task is gone) */
        }
        vTaskDelay(pdMS_TO_TICKS(ROOM_WAIT_MS));
    }
    uint8_t buf[sizeof(piece_t) + 256];
    size_t off = 0;
    bool first = true;
    do {
        size_t n = len - off < MUSE_SESSION_FRAME_MAX ? len - off : MUSE_SESSION_FRAME_MAX;
        bool last = off + n == len;
        piece_t p = { .token = (uint32_t)(uintptr_t)ctx, .status = (int16_t)(first ? status : 0),
                      .end = (uint8_t)(last && end), .first = first };
        /* A message buffer takes one message from one block: pieces of 256 bytes of data, so no copy of a whole
         * piece is needed on this task's stack. */
        size_t at = 0;
        do {
            size_t k = n - at < 256 ? n - at : 256;
            bool tail = at + k == n;
            piece_t q = p;
            q.status = at ? 0 : p.status;
            q.first = at ? 0 : p.first;
            q.end = tail ? p.end : 0;
            memcpy(buf, &q, sizeof(q));
            if (k) {
                memcpy(buf + sizeof(q), data + off + at, k);
            }
            xMessageBufferSend(rx, buf, sizeof(q) + k, pdMS_TO_TICKS(50));
            at += k;
        } while (at < n);
        off += n;
        first = false;
    } while (off < len);
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
}

/* The call task, under the side lock: what on_frame queued, as far as the call has room for it. */
static void take_frames(void)
{
    while (s_rx && !muse_voice_call_rx_full()) {
        size_t got = xMessageBufferReceive(s_rx, s_piece, PIECE_MAX, 0);
        if (got < sizeof(piece_t)) {
            return;
        }
        piece_t p;
        memcpy(&p, s_piece, sizeof(p));
        slot_t *s = &s_slot[p.token & 3];
        if (s->gen != (p.token >> 2) || !s->id) {
            continue;   /* a stream that was reset since */
        }
        int64_t id = s->id;
        if (p.status > 0 && !s->head) {
            s->head = true;
            s->status = p.status;
            muse_voice_call_head(id, p.status, NULL, 0);
        }
        if (got > sizeof(piece_t)) {
            s_rx_bytes += (uint32_t)(got - sizeof(piece_t));
            muse_voice_call_data(id, s_piece + sizeof(piece_t), got - sizeof(piece_t));
        }
        if ((p.end || p.status < 0) && s->id == id) {
            s->id = 0;
            muse_voice_call_stream_end(id, p.status >= 0, s->status);
        }
    }
}

/* ---- For the call (muse_voice_call_priv.h), under its side lock ---- */

int64_t muse_session_call_open(bool media, const char *path, const char *content_type, const char *body, bool end_body)
{
    int k = -1;
    for (int i = 0; i < SLOTS; i++) {
        if (!s_slot[i].id) {
            k = i;
            break;
        }
    }
    if (k < 0 || !muse_chat_ready()) {
        return 0;
    }
    char req_id[40];
    snprintf(req_id, sizeof(req_id), "muse-%08lx-%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    const char *headers[] = { "x-request-id", req_id, "x-app-id", "hatch-web",
                              "Content-Type", content_type ? content_type : "application/json",
                              "Accept", media ? "application/x-ndjson" : "application/json", NULL };
    slot_t *s = &s_slot[k];
    if (media) {
        s_up_stalled_us = 0;
        s_up_dropped = 0;
    }
    s->gen++;
    s->status = 0;
    s->head = false;
    uintptr_t token = (uintptr_t)s->gen << 2 | (uintptr_t)k;
    /* on_frame waits for this lock, so the id is in place before the first frame is looked at. */
    int64_t id = muse_link_req_open("POST", path, headers, false, on_frame, (void *)token);
    if (!id) {
        return 0;
    }
    s->id = id;
    size_t len = body ? strlen(body) : 0;
    if ((len || end_body) && !muse_link_req_send(id, body ? body : "", len, end_body, 3000)) {
        s->id = 0;
        s->gen++;
        muse_link_req_cancel(id);
        return 0;
    }
    return id;
}

bool muse_session_call_send(int64_t id, const uint8_t *data, size_t len, bool end_body)
{
    if (!muse_chat_ready()) {
        ESP_LOGW(TAG, "send: Link's session is not ready");
        return false;
    }
    if (!slot_of(id)) {
        return true;   /* the stream already ended: nothing to send it */
    }
    static const char APPEND[] = "{\"type\":\"input_audio_buffer.append\"";
    bool audio = !end_body && len > sizeof(APPEND) && !memcmp(data, APPEND, sizeof(APPEND) - 1);
    int64_t t0 = esp_timer_get_time();
    bool ok = muse_link_req_send(id, data, len, end_body,
                                 !audio ? SEND_WAIT_MS : s_up_stalled_us ? 0 : UPLINK_FIRST_WAIT_MS);
    if (ok) {
        if (s_up_stalled_us) {
            ESP_LOGW(TAG, "the uplink moves again after %d ms (%u appends dropped)",
                     (int)((t0 - s_up_stalled_us) / 1000), (unsigned)s_up_dropped);
            s_up_stalled_us = 0;
            s_up_dropped = 0;
        }
        return true;
    }
    if (audio) {
        s_up_dropped++;
        s_up_dropped_all++;
        if (!s_up_stalled_us) {
            s_up_stalled_us = t0;
            ESP_LOGW(TAG, "the uplink is stalled: the mic's audio is dropped until it moves");
        }
        if (t0 - s_up_stalled_us < UPLINK_DEAD_MS * 1000LL) {
            return true;
        }
    }
    if (!ok) {
        ESP_LOGW(TAG, "send of %u bytes refused after %d ms (free %u, largest %u)", (unsigned)len,
                 (int)((esp_timer_get_time() - t0) / 1000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    }
    return ok;
}

void muse_session_call_reset(int64_t id)
{
    slot_t *s = slot_of(id);
    if (s) {
        s->id = 0;
        s->gen++;
        muse_link_req_cancel(id);
    }
}

bool muse_session_call_connect(void)
{
    /* Link keeps its session up by itself: a call only waits a little for one that is coming back. */
    for (int i = 0; i < 50 && !muse_chat_ready(); i++) {
        muse_voice_call_side_unlock();
        vTaskDelay(pdMS_TO_TICKS(100));
        muse_voice_call_side_lock();
    }
    return muse_chat_ready();
}

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
/* Bench (the run-time stats are off in a device's build): each task's share of the CPU since the last line. A call
 * with software AES took the whole core, two thirds of it Link's session (2026-12-26). */
static void cpu_line(void)
{
    enum { MAX_T = 28 };
    static uint32_t last[MAX_T], last_total;
    static TaskHandle_t who[MAX_T];
    TaskStatus_t *st = malloc(MAX_T * sizeof(TaskStatus_t));
    uint32_t total = 0;
    UBaseType_t n = st ? uxTaskGetSystemState(st, MAX_T, &total) : 0;
    char out[200];
    int at = 0;
    uint32_t dt = total - last_total;
    for (UBaseType_t i = 0; i < n && dt; i++) {
        uint32_t prev = 0;
        int slot = -1;
        for (int k = 0; k < MAX_T; k++) {
            if (who[k] == st[i].xHandle) {
                prev = last[k];
                slot = k;
                break;
            }
            if (slot < 0 && !who[k]) {
                slot = k;
            }
        }
        uint32_t pct = (st[i].ulRunTimeCounter - prev) * 100 / dt;
        if (slot >= 0) {
            who[slot] = st[i].xHandle;
            last[slot] = st[i].ulRunTimeCounter;
        }
        if (pct >= 2 && at < (int)sizeof(out) - 24) {
            at += snprintf(out + at, sizeof(out) - at, "%s %u%% ", st[i].pcTaskName, (unsigned)pct);
        }
    }
    last_total = total;
    out[at] = '\0';
    free(st);
    ESP_LOGI(TAG, "cpu: %s", out);
}
#endif

static void drop_streams(void)
{
    for (int i = 0; i < SLOTS; i++) {
        if (s_slot[i].id) {
            muse_link_req_cancel(s_slot[i].id);
            s_slot[i].id = 0;
            s_slot[i].gen++;
        }
    }
}

static void call_task(void *arg)
{
    (void)arg;
    int64_t idle_since = 0;
    for (;;) {
        muse_voice_call_side_lock();
        bool up = muse_chat_ready();
        if (s_was_up && !up) {
            ESP_LOGW(TAG, "Link's session went down under the call");
            drop_streams();
            muse_voice_call_disconnected();
        }
        s_was_up = up;
        take_frames();
        if (!muse_voice_call_poll()) {
            /* A send failed, or Muse didn't confirm an end-call. A PSRAM board drops its voice session here; Link's
             * session is not this file's to drop, so the call's streams go and the call is told the same. */
            ESP_LOGW(TAG, "call send failed: dropping its streams");
            drop_streams();
            muse_voice_call_disconnected();
        }
        bool busy = muse_voice_call_busy();
        bool held = muse_voice_call_holds_buffers();
        muse_voice_call_side_unlock();
        static int64_t s_heap_log;
        if (held && esp_timer_get_time() - s_heap_log > STATS_EVERY_MS * 1000LL) {
            s_heap_log = esp_timer_get_time();
            unsigned spoken_ms, dropped, bad;
            muse_voice_call_stats(&spoken_ms, &dropped, &bad);
            int late_ms = s_late_ms_max;
            s_late_ms_max = 0;
            ESP_LOGI(TAG, "heap free %u, largest %u, min %u; stack %u free; in %u B, %u frames lost, %u late (%d ms at most since the last line); reply %u ms played, %u dropped, %u bad; mic %u ms lost, %u appends not sent; %u silent frames skipped",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)s_rx_bytes, (unsigned)s_dropped_frames,
                     (unsigned)s_stale_frames, late_ms, spoken_ms, dropped, bad, muse_voice_call_mic_lost_ms(),
                     (unsigned)s_up_dropped_all, (unsigned)s_skipped_silence);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
            cpu_line();
#endif
        }
        int64_t now = esp_timer_get_time();
        if (busy || held) {
            idle_since = 0;
        } else if (!idle_since) {
            idle_since = now;
        } else if (now - idle_since > LEAVE_AFTER_MS * 1000LL) {
            xSemaphoreTake(s_task_lock, portMAX_DELAY);
            if (!ulTaskNotifyTake(pdTRUE, 0)) {   /* no wake since the last poll: nothing new to take */
                ESP_LOGI(TAG, "idle: leaving (stack high water %u bytes free)",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
                s_task = NULL;
                /* on_frame may be in the buffer: it goes once nothing is open (no stream brings it a frame). */
                MessageBufferHandle_t rx = s_rx;
                s_rx = NULL;
                vTaskDelay(pdMS_TO_TICKS(60));
                vMessageBufferDelete(rx);
                free(s_piece);
                s_piece = NULL;
                if (s_dropped_frames) {
                    ESP_LOGI(TAG, "%u reply frames found no room and were dropped", (unsigned)s_dropped_frames);
                    s_dropped_frames = 0;
                    s_skipped_silence = 0;
                }
                s_stale_frames = 0;
                s_up_dropped_all = 0;
                xSemaphoreGive(s_task_lock);
                vTaskDelete(NULL);
            }
            xSemaphoreGive(s_task_lock);
            idle_since = 0;
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(busy ? POLL_BUSY_MS : POLL_IDLE_MS));
    }
}

/* Any task (never under the side lock's holder's own poll: the call wakes from the voice task). */
void muse_session_call_wake(void)
{
    if (!s_task_lock) {
        static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
        SemaphoreHandle_t made = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&mux);
        if (!s_task_lock) {
            s_task_lock = made;
            made = NULL;
        }
        portEXIT_CRITICAL(&mux);
        if (made) {
            vSemaphoreDelete(made);
        }
        if (!s_task_lock) {
            return;
        }
    }
    xSemaphoreTake(s_task_lock, portMAX_DELAY);
    if (!s_task) {
        if (!s_piece) {
            s_piece = malloc(PIECE_MAX);
        }
        if (!s_rx) {
            s_rx = xMessageBufferCreate(RX_FIFO_BYTES);
        }
        if (!s_piece || !s_rx || xTaskCreate(call_task, "muse_call", TASK_STACK, NULL, 5, &s_task) != pdPASS) {
            s_task = NULL;
            ESP_LOGE(TAG, "no memory for the call task");
        }
    }
    if (s_task) {
        xTaskNotifyGive(s_task);
    }
    xSemaphoreGive(s_task_lock);
}
