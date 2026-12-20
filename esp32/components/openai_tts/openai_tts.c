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
 * A muse_tts.h provider on OpenAI's Realtime API.
 *
 * One WebSocket to wss://api.openai.com/v1/realtime, opened on the first reply
 * and kept. Each reply is an out-of-band response ("conversation": "none"), so
 * no history builds up and every request costs only its own text and audio.
 * The model streams 24 kHz PCM as base64 in response.output_audio.delta events;
 * they go into a PSRAM ring that the session drains through read().
 *
 * Threads: the session calls start/read/state/cancel on its task and none of
 * them block. The worker task opens the socket and sends requests. The
 * WebSocket client's task delivers events. A generation counter, bumped by
 * every start() and cancel(), keeps audio of a dropped request out of the ring.
 * The API key is never logged.
 */
#include "openai_tts.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "muse_tts.h"
#include "sdkconfig.h"

static const char *TAG = "openai_tts";

#define RATE 24000
#define RING_BYTES (1536 * 1024)     /* 32 s of 24 kHz PCM: the model outruns the speaker */
#define CONNECT_WAIT_MS 8000         /* socket up and session.updated */
#define RING_WAIT_MS 30000           /* a full ring waits this long for the speaker */
#define TAIL_MS 300                  /* silence after the last word: the speaker stops at the end */
#define URL "wss://api.openai.com/v1/realtime?model=" CONFIG_MUSE_OPENAI_TTS_MODEL

#define INSTRUCTIONS                                                                               \
    "You are a text-to-speech voice. Read the user's message aloud exactly as written, word for "  \
    "word, in the language it is written in, with natural intonation. Do not answer it, comment "  \
    "on it, translate it, or add anything before or after it."

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static esp_websocket_client_handle_t s_ws;

/* Under s_lock. */
static uint8_t *s_ring;
static size_t s_head, s_count;       /* read position and bytes held */
static uint32_t s_gen;               /* bumped by start() and cancel() */
static char *s_text;                 /* the text start() left for the worker */
static uint32_t s_text_gen;
static char s_resp_id[64];           /* the response speaking s_gen, once created */
static char s_cancel_id[64];         /* a response to cancel on the server */
static bool s_got_audio;
static volatile muse_tts_state_t s_state = MUSE_TTS_IDLE;

/* The WebSocket client's task only. */
static volatile bool s_ready;        /* session.updated seen on this socket */
static char *s_msg;
static size_t s_msg_len, s_msg_cap;
static uint8_t *s_pcm;
static size_t s_pcm_cap;

static void *big_alloc(size_t n)
{
    return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static bool grow(void **buf, size_t *cap, size_t want)
{
    if (*cap >= want) {
        return true;
    }
    size_t n = want + want / 2;
    void *p = heap_caps_realloc(*buf, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) {
        return false;
    }
    *buf = p;
    *cap = n;
    return true;
}

/* ---- muse_tts.h provider (the session's task) ---- */

static void ring_reset_locked(void)
{
    s_head = 0;
    s_count = 0;
    s_got_audio = false;
}

static bool tts_start(const char *text)
{
    size_t n = strlen(text);
    char *copy = big_alloc(n + 1);
    if (!copy) {
        return false;
    }
    memcpy(copy, text, n + 1);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_gen++;
    ring_reset_locked();
    if (s_resp_id[0]) {
        strlcpy(s_cancel_id, s_resp_id, sizeof(s_cancel_id));
        s_resp_id[0] = '\0';
    }
    free(s_text);
    s_text = copy;
    s_text_gen = s_gen;
    s_state = MUSE_TTS_RUNNING;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
    return true;
}

static size_t tts_read(uint8_t *buf, size_t len)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t n = len < s_count ? len : s_count;
    size_t first = RING_BYTES - s_head < n ? RING_BYTES - s_head : n;
    memcpy(buf, s_ring + s_head, first);
    memcpy(buf + first, s_ring, n - first);
    s_head = (s_head + n) % RING_BYTES;
    s_count -= n;
    xSemaphoreGive(s_lock);
    return n;
}

static muse_tts_state_t tts_state(void)
{
    return s_state;
}

static void tts_cancel(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_gen++;
    ring_reset_locked();
    free(s_text);
    s_text = NULL;
    if (s_resp_id[0]) {
        strlcpy(s_cancel_id, s_resp_id, sizeof(s_cancel_id));
        s_resp_id[0] = '\0';
    }
    s_state = MUSE_TTS_IDLE;
    xSemaphoreGive(s_lock);
    xTaskNotifyGive(s_task);
}

static const muse_tts_provider_t s_provider = {
    .start = tts_start,
    .read = tts_read,
    .state = tts_state,
    .cancel = tts_cancel,
    .pcm_rate = RATE,
};

/* Ends request `gen`, if it's still the current one. */
static void finish(uint32_t gen, muse_tts_state_t st)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (gen == s_gen && s_state == MUSE_TTS_RUNNING) {
        s_state = st;
        s_resp_id[0] = '\0';
    }
    xSemaphoreGive(s_lock);
}

/* ---- Events (the WebSocket client's task) ---- */

static bool send_json(cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    if (!s) {
        return false;
    }
    int rc = esp_websocket_client_send_text(s_ws, s, strlen(s), pdMS_TO_TICKS(5000));
    cJSON_free(s);
    return rc >= 0;
}

static void send_session_update(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "session.update");
    cJSON *session = cJSON_AddObjectToObject(root, "session");
    cJSON_AddStringToObject(session, "type", "realtime");
    cJSON_AddStringToObject(session, "instructions", INSTRUCTIONS);
    cJSON *mods = cJSON_AddArrayToObject(session, "output_modalities");
    cJSON_AddItemToArray(mods, cJSON_CreateString("audio"));
    cJSON *out = cJSON_AddObjectToObject(cJSON_AddObjectToObject(session, "audio"), "output");
    cJSON *fmt = cJSON_AddObjectToObject(out, "format");
    cJSON_AddStringToObject(fmt, "type", "audio/pcm");
    cJSON_AddNumberToObject(fmt, "rate", RATE);
    cJSON_AddStringToObject(out, "voice", CONFIG_MUSE_OPENAI_TTS_VOICE);
    if (!send_json(root)) {
        ESP_LOGW(TAG, "session.update not sent");
    }
    cJSON_Delete(root);
}

/* Appends PCM for request `gen`, waiting for room while it stays current. */
static void ring_write(uint32_t gen, const uint8_t *p, size_t n)
{
    TickType_t start = xTaskGetTickCount();
    while (n) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (gen != s_gen) {
            xSemaphoreGive(s_lock);
            return;
        }
        size_t room = RING_BYTES - s_count;
        size_t k = n < room ? n : room;
        size_t tail = (s_head + s_count) % RING_BYTES;
        size_t first = RING_BYTES - tail < k ? RING_BYTES - tail : k;
        memcpy(s_ring + tail, p, first);
        memcpy(s_ring, p + first, k - first);
        s_count += k;
        s_got_audio |= k > 0;
        xSemaphoreGive(s_lock);
        p += k;
        n -= k;
        if (n) {
            if (xTaskGetTickCount() - start > pdMS_TO_TICKS(RING_WAIT_MS)) {
                ESP_LOGW(TAG, "speaker stalled: dropping %u bytes", (unsigned)n);
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

/* The value of "key":"..." in a flat stretch of JSON (no escapes in it). */
static bool json_str(const char *json, const char *key, char *out, size_t cap)
{
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) {
        return false;
    }
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= cap) {
        return false;
    }
    memcpy(out, p, e - p);
    out[e - p] = '\0';
    return true;
}

static void on_audio_delta(const char *json)
{
    char id[64];
    if (!json_str(json, "response_id", id, sizeof(id))) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool ours = s_resp_id[0] && !strcmp(id, s_resp_id);
    uint32_t gen = s_gen;
    xSemaphoreGive(s_lock);
    if (!ours) {
        return;
    }
    const char *d = strstr(json, "\"delta\":\"");
    if (!d) {
        return;
    }
    d += 9;
    const char *e = strchr(d, '"');
    if (!e) {
        return;
    }
    size_t b64 = e - d, n = 0;
    if (!grow((void **)&s_pcm, &s_pcm_cap, b64 / 4 * 3 + 4) ||
        mbedtls_base64_decode(s_pcm, s_pcm_cap, &n, (const unsigned char *)d, b64) != 0) {
        ESP_LOGW(TAG, "audio delta not decoded");
        return;
    }
    ring_write(gen, s_pcm, n);
}

static void on_message(const char *json)
{
    char type[48];
    if (!json_str(json, "type", type, sizeof(type))) {
        return;
    }
    if (!strcmp(type, "response.output_audio.delta") || !strcmp(type, "response.audio.delta")) {
        on_audio_delta(json);
        return;
    }
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        return;
    }
    if (!strcmp(type, "session.updated")) {
        s_ready = true;
        ESP_LOGI(TAG, "session ready (%s, voice %s)", CONFIG_MUSE_OPENAI_TTS_MODEL, CONFIG_MUSE_OPENAI_TTS_VOICE);
    } else if (!strcmp(type, "response.created")) {
        cJSON *resp = cJSON_GetObjectItem(root, "response");
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(resp, "id"));
        const char *g = cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetObjectItem(resp, "metadata"), "gen"));
        if (id && g) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            if ((uint32_t)strtoul(g, NULL, 10) == s_gen && s_state == MUSE_TTS_RUNNING) {
                strlcpy(s_resp_id, id, sizeof(s_resp_id));
            } else {
                strlcpy(s_cancel_id, id, sizeof(s_cancel_id));   /* dropped before it began */
                xTaskNotifyGive(s_task);
            }
            xSemaphoreGive(s_lock);
        }
    } else if (!strcmp(type, "response.done")) {
        cJSON *resp = cJSON_GetObjectItem(root, "response");
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(resp, "id"));
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status"));
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool ours = id && s_resp_id[0] && !strcmp(id, s_resp_id);
        uint32_t gen = s_gen;
        bool audio = s_got_audio;
        xSemaphoreGive(s_lock);
        if (ours && audio) {
            /* The model's audio ends on the last syllable, and playback stops
             * the moment the audio does, which clipped it: a short silence
             * lets the last word ring out. */
            static const uint8_t zeros[1024];
            for (size_t left = RATE * 2 * TAIL_MS / 1000; left;) {
                size_t k = left < sizeof(zeros) ? left : sizeof(zeros);
                ring_write(gen, zeros, k);
                left -= k;
            }
        }
        if (ours) {
            bool ok = status && !strcmp(status, "completed") && audio;
            if (!ok) {
                ESP_LOGW(TAG, "response %s%s", status ? status : "ended", audio ? "" : " with no audio");
            }
            finish(gen, ok || audio ? MUSE_TTS_DONE : MUSE_TTS_FAILED);
        }
    } else if (!strcmp(type, "error")) {
        cJSON *err = cJSON_GetObjectItem(root, "error");
        const char *msg = cJSON_GetStringValue(cJSON_GetObjectItem(err, "message"));
        const char *code = cJSON_GetStringValue(cJSON_GetObjectItem(err, "code"));
        ESP_LOGW(TAG, "error: %s (%s)", msg ? msg : "?", code ? code : "no code");
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool waiting = s_state == MUSE_TTS_RUNNING && !s_resp_id[0];   /* the request itself was refused */
        uint32_t gen = s_gen;
        xSemaphoreGive(s_lock);
        if (waiting && !(code && !strcmp(code, "response_cancel_not_active"))) {
            finish(gen, MUSE_TTS_FAILED);
        }
    }
    cJSON_Delete(root);
}

static void on_ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *ev = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "connected");
        s_msg_len = 0;
        send_session_update();
        break;
    case WEBSOCKET_EVENT_DATA:
        if (ev->op_code != 0x01 && ev->op_code != 0x00) {
            break;   /* pings, pongs, close */
        }
        if (ev->payload_offset == 0 && ev->op_code == 0x01) {
            s_msg_len = 0;
        }
        if (!grow((void **)&s_msg, &s_msg_cap, s_msg_len + ev->data_len + 1)) {
            ESP_LOGW(TAG, "no memory for a %d-byte message", ev->payload_len);
            s_msg_len = 0;
            break;
        }
        memcpy(s_msg + s_msg_len, ev->data_ptr, ev->data_len);
        s_msg_len += ev->data_len;
        if (ev->payload_offset + ev->data_len >= ev->payload_len && ev->fin) {
            s_msg[s_msg_len] = '\0';
            on_message(s_msg);
            s_msg_len = 0;
        }
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR: {
        if (s_ready || id == WEBSOCKET_EVENT_ERROR) {
            ESP_LOGW(TAG, "socket %s", id == WEBSOCKET_EVENT_ERROR ? "error" : "closed");
        }
        s_ready = false;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        uint32_t gen = s_gen;
        xSemaphoreGive(s_lock);
        finish(gen, s_got_audio ? MUSE_TTS_DONE : MUSE_TTS_FAILED);
        break;
    }
    default:
        break;
    }
}

/* ---- Worker ---- */

static bool ws_open(void)
{
    if (s_ws && s_ready && esp_websocket_client_is_connected(s_ws)) {
        return true;
    }
    if (s_ws) {
        esp_websocket_client_stop(s_ws);
        esp_websocket_client_destroy(s_ws);
        s_ws = NULL;
    }
    s_ready = false;
    static char headers[256];
    snprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\n", CONFIG_MUSE_OPENAI_API_KEY);
    const esp_websocket_client_config_t cfg = {
        .uri = URL,
        .headers = headers,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 4096,
        .task_stack = 6144,
        .network_timeout_ms = 10000,
        .disable_auto_reconnect = true,
    };
    s_ws = esp_websocket_client_init(&cfg);
    if (!s_ws) {
        return false;
    }
    esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, on_ws_event, NULL);
    if (esp_websocket_client_start(s_ws) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < CONNECT_WAIT_MS / 50 && !s_ready; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!s_ready) {
        ESP_LOGW(TAG, "no session from %s", CONFIG_MUSE_OPENAI_TTS_MODEL);
    }
    return s_ready;
}

static void send_request(const char *text, uint32_t gen)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "type", "response.create");
    cJSON *resp = cJSON_AddObjectToObject(root, "response");
    cJSON_AddStringToObject(resp, "conversation", "none");
    cJSON_AddStringToObject(resp, "instructions", INSTRUCTIONS);
    cJSON *mods = cJSON_AddArrayToObject(resp, "output_modalities");
    cJSON_AddItemToArray(mods, cJSON_CreateString("audio"));
    char g[12];
    snprintf(g, sizeof(g), "%lu", (unsigned long)gen);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(resp, "metadata"), "gen", g);
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "message");
    cJSON_AddStringToObject(msg, "role", "user");
    cJSON *part = cJSON_CreateObject();
    cJSON_AddStringToObject(part, "type", "input_text");
    cJSON_AddStringToObject(part, "text", text);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(msg, "content"), part);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(resp, "input"), msg);
    if (!send_json(root)) {
        ESP_LOGW(TAG, "request not sent");
        finish(gen, MUSE_TTS_FAILED);
    }
    cJSON_Delete(root);
}

static void worker(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        char cancel[64];
        strlcpy(cancel, s_cancel_id, sizeof(cancel));
        s_cancel_id[0] = '\0';
        char *text = s_text_gen == s_gen ? s_text : NULL;
        if (text) {
            s_text = NULL;
        }
        uint32_t gen = s_gen;
        xSemaphoreGive(s_lock);

        if (cancel[0] && s_ws && s_ready) {
            cJSON *root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "type", "response.cancel");
            cJSON_AddStringToObject(root, "response_id", cancel);
            send_json(root);
            cJSON_Delete(root);
        }
        if (text) {
            if (ws_open()) {
                send_request(text, gen);
            } else {
                finish(gen, MUSE_TTS_FAILED);
            }
            free(text);
        }
    }
}

void openai_tts_register(void)
{
    if (!CONFIG_MUSE_OPENAI_API_KEY[0]) {
        ESP_LOGW(TAG, "no OpenAI API key: replies stay text");
        return;
    }
    s_lock = xSemaphoreCreateMutex();
    s_ring = big_alloc(RING_BYTES);
    if (!s_lock || !s_ring ||
        xTaskCreatePinnedToCoreWithCaps(worker, "openai_tts", 6144, NULL, 4, &s_task, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "not started: no memory");
        return;
    }
    muse_tts_set_provider(&s_provider);
    ESP_LOGI(TAG, "speaking replies with %s", CONFIG_MUSE_OPENAI_TTS_MODEL);
}
