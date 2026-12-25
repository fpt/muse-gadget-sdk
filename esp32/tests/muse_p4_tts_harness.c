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

/* components/muse_p4_tts/muse_p4_tts.c on a fake p4_tts: what the voice session gets from it. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_p4_tts.h"
#include "muse_tts.h"
#include "p4_tts.h"

static const muse_tts_provider_t *tts;
void muse_tts_set_provider(const muse_tts_provider_t *p) { tts = p; }

/* p4_tts: `left` bytes are ready to read. */
struct p4_tts_engine { int unused; };
const p4_tts_engine_t p4_tts_english;
static esp_err_t init_result;
static int inits, starts, cancels;
static p4_tts_state_t state;
static size_t left;
esp_err_t p4_tts_init(const p4_tts_engine_t *engine) { assert(engine == P4_TTS_ENGINE); inits++; return init_result; }
bool p4_tts_start(const char *text) { assert(!strcmp(text, "Hello")); starts++; state = P4_TTS_RUNNING; return true; }
size_t p4_tts_read(uint8_t *buf, size_t len)
{
    size_t n = len < left ? len : left;
    memset(buf, 0x55, n);
    left -= n;
    return n;
}
p4_tts_state_t p4_tts_state(void) { return state; }
void p4_tts_cancel(void) { cancels++; state = P4_TTS_IDLE; left = 0; }
void p4_tts_stats(p4_tts_stats_t *out) { memset(out, 0, sizeof *out); }

static TaskFunction_t task;
static bool no_task;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    (void)name; (void)stack; (void)arg; (void)prio; (void)out;
    task = no_task ? NULL : fn;
    return no_task ? pdFAIL : pdPASS;
}
void vTaskDelete(TaskHandle_t t) { (void)t; }

/* Reads as the session does, state first, until the end. Returns the bytes of speech; *silence gets the zeros after. */
static size_t drain(size_t chunk, size_t *silence)
{
    uint8_t buf[4096];
    size_t speech = 0;
    *silence = 0;
    for (int empty = 0; empty < 2;) {
        muse_tts_state_t st = tts->state();
        size_t n = tts->read(buf, chunk);
        assert(n <= chunk && n % 2 == 0);
        for (size_t i = 0; i < n; i++) {
            assert(buf[i] == 0x55 || buf[i] == 0);
            assert(buf[i] == 0 || !*silence);   /* no speech after the silence */
            *(buf[i] ? &speech : silence) += 1;
        }
        empty = !n && st != MUSE_TTS_RUNNING ? empty + 1 : 0;
    }
    return speech;
}

int main(void)
{
    size_t silence;
    uint8_t buf[64];

    muse_p4_tts_register();
    assert(tts && tts->pcm_rate == 24000);
    assert(!tts->start("Hello") && !starts && !inits);   /* not loaded: shown in silence */

    /* No task, or no models: declined for good. */
    no_task = true;
    muse_p4_tts_load();
    no_task = false;
    init_result = ESP_ERR_NOT_FOUND;
    muse_p4_tts_load();
    task(NULL);
    assert(inits == 1 && !tts->start("Hello") && !starts);

    init_result = ESP_OK;
    muse_p4_tts_load();
    assert(!tts->start("Hello"));   /* still loading */
    task(NULL);

    /* A reply: nothing while none is ready, then the speech and 300 ms of silence, once. */
    for (size_t chunk = 2; chunk <= 4096; chunk = chunk * 3 + 2) {
        assert(tts->start("Hello") && tts->state() == MUSE_TTS_RUNNING);
        assert(tts->read(buf, sizeof buf) == 0);
        left = 10000;
        assert(tts->read(buf, 2) == 2);
        state = P4_TTS_DONE;
        assert(drain(chunk, &silence) == 9998 && silence == 24000 * 2 * 3 / 10);
    }

    /* No audio at all (a text with nothing to say): an end without any, so the session shows the message. */
    assert(tts->start("Hello"));
    state = P4_TTS_DONE;
    assert(drain(64, &silence) == 0 && silence == 0);

    /* Failed on the way: what there was, and the failure. */
    assert(tts->start("Hello"));
    left = 100;
    state = P4_TTS_FAILED;
    assert(tts->state() == MUSE_TTS_FAILED && drain(64, &silence) == 100 && silence == 0);

    /* Cancelled in the middle of the silence: none of it comes out later. */
    assert(tts->start("Hello"));
    left = 10;
    state = P4_TTS_DONE;
    assert(tts->read(buf, sizeof buf) == 10 && tts->read(buf, sizeof buf) == sizeof buf);
    tts->cancel();
    assert(cancels == 1 && tts->state() == MUSE_TTS_IDLE && tts->read(buf, sizeof buf) == 0);
    puts("ok");
    return 0;
}
