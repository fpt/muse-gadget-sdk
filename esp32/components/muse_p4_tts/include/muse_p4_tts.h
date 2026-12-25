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
 * Speaks Muse's replies on an ESP32-P4 itself (CONFIG_MUSE_P4_TTS): a
 * muse_tts.h provider on the fpt/p4_tts component.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the provider, before the Muse session starts. It declines every
 * reply, which is then shown in silence, until the voice is loaded. */
void muse_p4_tts_register(void);

/* Loads the voice from flash, for a few seconds on a task of its own. Call it
 * once the display and audio are up: p4_tts takes what internal RAM is free
 * then and puts the rest in PSRAM, so it can't take theirs. If it fails (no
 * models in flash, too little memory), replies stay silent captions. */
void muse_p4_tts_load(void);

#ifdef __cplusplus
}
#endif
