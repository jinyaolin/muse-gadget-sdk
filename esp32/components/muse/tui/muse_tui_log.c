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


#include "muse_tui_log.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "muse_tui_priv.h"

/* Entries one after another: who ('U' or 'M'), the text, a NUL. */
#define LOG_BYTES 2048
#define ENTRY_MAX 600   /* one entry's text; the rest of a longer one isn't kept */

static char s_log[LOG_BYTES];
static size_t s_len;        /* bytes used */
static size_t s_last;       /* where the last entry starts; s_len when there is none */
static uint32_t s_version;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static bool lock(void)
{
    if (!s_lock) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_mux);
        if (!s_lock) {
            s_lock = m;
            m = NULL;
        }
        portEXIT_CRITICAL(&s_mux);
        if (m) {
            vSemaphoreDelete(m);
        }
    }
    return s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE;
}

/* The oldest entry goes. */
static void drop_first(void)
{
    size_t n = strlen(s_log + 1) + 2;
    memmove(s_log, s_log + n, s_len - n);
    s_len -= n;
    s_last = s_last >= n ? s_last - n : s_len;
}

void muse_tui_log_add(char who, const char *text, bool more)
{
    while (*text == ' ' || *text == '\n') {
        text++;
    }
    size_t n = strlen(text);
    if (!n || !lock()) {
        return;
    }
    bool join = more && s_last < s_len && s_log[s_last] == who;
    size_t have = join ? s_len - s_last - 2 : 0;
    if (have >= ENTRY_MAX) {
        xSemaphoreGive(s_lock);
        return;
    }
    if (have + n > ENTRY_MAX) {
        n = ENTRY_MAX - have;
        while (n && ((uint8_t)text[n] & 0xC0) == 0x80) {
            n--;   /* whole characters */
        }
    }
    /* Latin words a page apart keep a space between them. */
    bool space = join && (uint8_t)s_log[s_len - 2] < 0x80 && s_log[s_len - 2] != ' ' && (uint8_t)text[0] < 0x80;
    size_t need = n + (space ? 1 : 0) + (join ? 0 : 2);
    while (s_len + need > LOG_BYTES && s_last > 0 && s_last < s_len) {
        drop_first();
    }
    if (s_len + need > LOG_BYTES) {
        if (join) {   /* the entry alone fills the log: no more of it */
            xSemaphoreGive(s_lock);
            return;
        }
        s_len = 0;
    }
    if (join) {
        s_len--;   /* over its NUL */
        if (space) {
            s_log[s_len++] = ' ';
        }
    } else {
        s_last = s_len;
        s_log[s_len++] = who;
    }
    for (size_t i = 0; i < n; i++) {
        s_log[s_len++] = text[i] == '\n' ? ' ' : text[i];
    }
    s_log[s_len++] = '\0';
    s_version++;
    xSemaphoreGive(s_lock);
}

uint32_t muse_tui_log_version(void)
{
    return s_version;
}

int muse_tui_log_lines(uint16_t *at, int max, int w)
{
    if (!lock()) {
        return 0;
    }
    int n = 0;
    char line[64];
    for (size_t e = 0; e < s_len; e += strlen(s_log + e + 1) + 2) {
        for (const char *p = s_log + e + 1; *p;) {
            if (n == max) {
                memmove(at, at + 1, (size_t)(max - 1) * sizeof(*at));
                n--;
            }
            at[n++] = (uint16_t)(p - s_log);
            p = muse_tui_wrap(p, w, line, sizeof(line));
        }
    }
    xSemaphoreGive(s_lock);
    return n;
}

char muse_tui_log_line(uint32_t version, uint16_t at, int w, char *out, size_t cap)
{
    out[0] = '\0';
    if (!lock()) {
        return 0;
    }
    char who = 0;
    if (version == s_version && at < s_len) {
        size_t e = 0;
        for (size_t next; (next = e + strlen(s_log + e + 1) + 2) <= at; e = next) {
        }
        who = s_log[e];
        muse_tui_wrap(s_log + at, w, out, cap);
    }
    xSemaphoreGive(s_lock);
    return who;
}
