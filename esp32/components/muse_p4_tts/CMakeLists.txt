# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Muse's replies spoken on an ESP32-P4 itself, by the registry component
# fpt/p4_tts (devices/waveshare-p4-lcd43.md, Offline speech). With
# MUSE_P4_TTS=n this registers empty, and idf_component.yml's rule keeps
# p4_tts out of the build; with it, the component manager adds p4_tts to this
# component's requirements.
set(srcs)
if(CONFIG_MUSE_P4_TTS)
    list(APPEND srcs "muse_p4_tts.c")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    PRIV_REQUIRES muse esp_timer heap
)
