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
 * A muse_tts.h provider on fpt/p4_tts. The two APIs match: p4_tts makes speech
 * on its own tasks into a ring in PSRAM, and none of its functions wait for it.
 * The session calls all four functions on its task, as p4_tts asks.
 */
#include "muse_p4_tts.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_tts.h"
#include "p4_tts.h"

static const char *TAG = "muse_p4_tts";

/* Silence after the last word: the speaker stops the moment the audio ends,
 * which would clip it. */
#define TAIL_MS 300
#define TAIL_BYTES (P4_TTS_RATE * 2 * TAIL_MS / 1000)

static atomic_bool s_ready;

/* The session's task only. */
static bool s_spoke;    /* this request has made audio */
static size_t s_tail;   /* silence still to hand over */

static bool tts_start(const char *text)
{
    s_spoke = false;
    s_tail = TAIL_BYTES;
    return atomic_load(&s_ready) && p4_tts_start(text);
}

static void log_stats(void)
{
    p4_tts_stats_t s;
    p4_tts_stats(&s);
    ESP_LOGI(TAG,
             "%" PRIu32 " ms of speech made in %" PRIu32 " ms, first audio after %" PRIu32 " ms, gaps %" PRIu32
             " ms, %" PRIu32 " underruns; internal RAM free %u, least %u",
             s.audio_ms, s.text_ms + s.synth_ms, s.first_read_ms, s.gap_ms, s.underruns,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static size_t tts_read(uint8_t *buf, size_t len)
{
    p4_tts_state_t state = p4_tts_state();   /* before reading: DONE and then nothing to read is the end */
    size_t n = p4_tts_read(buf, len);
    if (n) {
        s_spoke = true;
        return n;
    }
    if (state != P4_TTS_DONE || !s_spoke || !s_tail) {
        return 0;
    }
    if (s_tail == TAIL_BYTES) {
        log_stats();
    }
    n = (len < s_tail ? len : s_tail) & ~(size_t)1;   /* whole samples */
    memset(buf, 0, n);
    s_tail -= n;
    return n;
}

static muse_tts_state_t tts_state(void)
{
    switch (p4_tts_state()) {
    case P4_TTS_RUNNING: return MUSE_TTS_RUNNING;
    case P4_TTS_DONE:    return MUSE_TTS_DONE;
    case P4_TTS_FAILED:  return MUSE_TTS_FAILED;
    default:             return MUSE_TTS_IDLE;
    }
}

static const muse_tts_provider_t s_provider = {
    .start = tts_start,
    .read = tts_read,
    .state = tts_state,
    .cancel = p4_tts_cancel,
    .pcm_rate = P4_TTS_RATE,
};

void muse_p4_tts_register(void)
{
    muse_tts_set_provider(&s_provider);
}

static void load_task(void *arg)
{
    (void)arg;
    size_t internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int64_t t = esp_timer_get_time();
    esp_err_t err = p4_tts_init(P4_TTS_ENGINE);
    if (err == ESP_OK) {
        atomic_store(&s_ready, true);
        ESP_LOGI(TAG, "voice loaded in %d ms; internal RAM free %u, was %u",
                 (int)((esp_timer_get_time() - t) / 1000), (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)internal);
    } else if (err == ESP_ERR_NOT_FOUND) {
        ESP_LOGE(TAG, "no voice in flash: write it with tools/muse/board.sh models. Replies stay text");
    } else {
        ESP_LOGE(TAG, "voice not loaded (%s): replies stay text", esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

void muse_p4_tts_load(void)
{
    /* An internal stack, as it reads flash; given back once the voice is loaded. */
    if (xTaskCreate(load_task, "p4_tts_load", 8192, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "voice not loaded: no memory for its task. Replies stay text");
    }
}
