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
 * Speaks Muse's replies through OpenAI's Realtime API (CONFIG_MUSE_OPENAI_TTS):
 * a muse_tts.h provider that sends each reply's text to the model with
 * instructions to read it aloud, and hands the 24 kHz PCM it streams back to
 * the voice session.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the provider with muse_tts_set_provider(), before the Muse
 * session starts. Does nothing without CONFIG_MUSE_OPENAI_TTS or an API key. */
void openai_tts_register(void);

#ifdef __cplusplus
}
#endif
