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

#pragma once

/* Between the Muse session (muse_chat_session.cpp) and the realtime call
 * running over it (muse_voice_call.cpp). Session task only, except where noted. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"   /* the tables' sizes depend on it: the same in every file */
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- muse_chat_session.cpp, for the call ---- */

/* The most body one inbound frame can carry (the session's reassembly scratch). */
#if CONFIG_MUSE_REALTIME_VOICE_LINK
/* muse_call_link.c hands a frame over in pieces of at most this, asking muse_voice_call_rx_full() between them. */
#define MUSE_SESSION_FRAME_MAX 1024
#else
#define MUSE_SESSION_FRAME_MAX (64 * 1024)
#endif

/* Opens a POST stream: the media (`media`) or an end-call. Returns its id, or
 * 0 if the connection failed. */
int64_t muse_session_call_open(bool media, const char *path, const char *content_type, const char *body, bool end_body);
bool muse_session_call_send(int64_t id, const uint8_t *data, size_t len, bool end_body);
void muse_session_call_reset(int64_t id);
/* Connects if need be (blocking); false if Muse can't be reached. */
bool muse_session_call_connect(void);
/* Any task: wakes the session task to look at the call's commands. */
void muse_session_call_wake(void);
/* With CONFIG_MUSE_REALTIME_VOICE_CALL_REGISTER: registers the device on the call's connection for the start gen
 * (muse_call_register.h), once per start; true while the call should wait for the answer (bounded), false once it may
 * be placed (registered, refused, unanswered, or nothing to register). */
bool muse_session_call_register(uint32_t gen);

/* ---- muse_voice_call.cpp, for the session ---- */

/* From muse_chat_start(): queues and buffers. */
bool muse_voice_call_init(void);
/* Each pass of the session loop, connected or not. False: the connection has
 * to go, because a send failed or Muse didn't confirm an end-call (dropping
 * the connection is what then ends the call on Muse's side). */
bool muse_voice_call_poll(void);
/* A call is starting, running or ending: poll quickly, don't idle-close. */
bool muse_voice_call_busy(void);
/* The reply buffer can't take another frame's audio: leave the socket for now. */
bool muse_voice_call_rx_full(void);
/* Frames on the call's streams. `date` is the response's Date header, or NULL. */
void muse_voice_call_head(int64_t id, int status, const char *date, size_t date_len);
void muse_voice_call_data(int64_t id, const uint8_t *data, size_t len);
void muse_voice_call_stream_end(int64_t id, bool ok, int status);
/* The connection is gone (from disconnect()). */
void muse_voice_call_disconnected(void);

#if CONFIG_MUSE_REALTIME_VOICE_LINK
/* ---- muse_voice_call.cpp, for muse_call_link.c and the voice task (no PSRAM) ---- */
/* The session's side of the call (poll, head, data, stream_end, disconnected, rx_full) runs on two tasks there, Link's
 * session task and muse_call_link's own: each holds this around its calls. */
void muse_voice_call_side_lock(void);
void muse_voice_call_side_unlock(void);
/* The voice task, once a call's ENDED is read: the call's buffers go back to the heap as soon as nothing is open. */
void muse_voice_call_release(void);
/* The call's buffers are allocated (a call is up, starting or ending). */
bool muse_voice_call_holds_buffers(void);
/* Reply audio the speaker took (ms), audio dropped, and bad audio or lines, in the current call. */
void muse_voice_call_stats(unsigned *spoken_ms, unsigned *dropped, unsigned *bad);
/* Held speech this call's mic buffer had no room for, ms. */
unsigned muse_voice_call_mic_lost_ms(void);
#endif

/* ---- The platform's, optional ---- */

/* Keeps one muse_vc_saved_record() across a restart (rec NULL: forget it);
 * load returns its length, 0 if none. With CONFIG_MUSE_REALTIME_VOICE_SAVED_CALL
 * the platform defines both, in any of its files (an image without them fails to
 * link). Off, they're weak no-ops: the ESP32 keeps it in RAM only (this task's
 * stack is in PSRAM, which flash writes can't run on). */
bool muse_voice_call_save(const char *rec);
size_t muse_voice_call_load(char *out, size_t cap);
/* With MUSE_REALTIME_VOICE_CALL_HOOKS, asked at each call's admission: whether Muse greets first, and that call's quiet
 * and length limits in seconds (0: the setting; kept within the settings' ranges, 15-1800 and 60-7200). The firmware
 * defines all three, in any of its files: there are no defaults, so an image without them fails to link. They run on
 * this task (its stack in PSRAM: no flash reads or writes) and must answer at once. */
bool muse_voice_call_greeting(void);
int muse_voice_call_idle_s(void);
int muse_voice_call_max_s(void);

#ifdef __cplusplus
}
#endif
