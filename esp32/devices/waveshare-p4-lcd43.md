<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (experimental)

The P4 runs Muse on the 480×800 ST7701 panel over 2-lane MIPI-DSI, with GT911 touch, an ES8311 for the
speaker and an ES7210 for the two mics. The onboard ESP32-C6 provides Wi-Fi and BLE over ESP-Hosted SDIO,
wired as on the [3.5](waveshare-p4-lcd35.md). The console is UART0 on the CH343 USB bridge (`1a86:55d3`).

Pins come from Waveshare's schematic (PCB Rev1.2) and their
[examples](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3), whose `docs/HARDWARE.md`
checks the two against each other. The board file drives the panel, touch and codecs itself: Waveshare's
BSP pins LVGL 9.5.0 and `esp_lvgl_adapter` 0.8 or later, which the rest of Muse doesn't use.

**Status:** runs on a board with P4 silicon v3.2: the UI draws smoothly and takes touch, it pairs and stays
connected to Muse, and voice turns work from BOOT and from the screen's microphone. Wi-Fi and BLE need the
C6 on ESP-Hosted 2.12.13 (below).

## Buttons and power

The edge buttons are RESET, BOOT and POWER. BOOT (GPIO35) is push-to-talk, and so is the microphone on the
screen.

POWER switches the board's 5 V rail through its own latch. Nothing connects it to the P4, so the firmware
can't see a press or power the board off, and Settings has no Power off.

The LiPo connector (BAT) charges through an ETA6098. Its charge status goes only to test point TP1, and no
USB sense reaches the P4. The battery's voltage reaches GPIO20 through a 200K/100K divider, and Muse shows a
percentage estimated from it. Muse can't tell USB from battery on this board, so on USB the percentage
reads the charging cell (near 100%), with no charging mark. With no cell fitted, the charger holds the
battery line at a steady 4.2 V, so USB alone also reads 100%. Low battery shows a warning, but Muse can't
switch the board off.

## Build

Activate ESP-IDF **v6.0.3** with the `esp32p4` tools installed:

```sh
tools/muse/board.sh build p4lcd43
```

Or directly:

```sh
idf.py -B build-muse-waveshare-p4-lcd43 -DIDF_TARGET=esp32p4 -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-waveshare-p4-lcd43" build
```

The overlay targets P4 silicon v3.x and uses only the first 16 MB of the 32 MB flash, except with
[offline speech](#offline-speech). The silicon notes on
the [3.5's page](waveshare-p4-lcd35.md#build) apply here too.

## Offline speech

Muse's replies can be spoken on the chip, in English or Japanese, with no speech service, key or network:
`components/muse_p4_tts` connects the registry component
[`fpt/p4_tts`](https://components.espressif.com/components/fpt/p4_tts) to the hook in
`components/muse/muse_tts.h`. It's off by default, and one language goes into a build:

```sh
export MUSE_P4TTS_EN=1                          # or: export MUSE_P4TTS_JA=1 MUSE_CJK=1
tools/muse/board.sh build p4lcd43
tools/muse/board.sh flash p4lcd43
tools/muse/board.sh models p4lcd43              # the voice: once, or after changing the language
```

`MUSE_CJK=1` adds the font that Japanese captions need. Japanese has two voices in the same models, yamato and
mio: `CONFIG_P4_TTS_JAPANESE_VOICE_MIO=y` in `devices/sdkconfig.muse-p4-tts-ja` chooses mio.

`p4_tts` 0.2 also has German, Spanish, French and Italian voices, which Muse can't use as it is: they speak
phonemes, and neither `p4_tts` nor this SDK makes those from text. The component's README says what they need.

| | English | Japanese |
|---|---|---|
| Overlay | [`sdkconfig.muse-p4-tts-en`](sdkconfig.muse-p4-tts-en) | [`sdkconfig.muse-p4-tts-ja`](sdkconfig.muse-p4-tts-ja) |
| Partition table | [`partitions_muse_p4_tts_en.csv`](../partitions_muse_p4_tts_en.csv) | [`partitions_muse_p4_tts_ja.csv`](../partitions_muse_p4_tts_ja.csv) |
| Models in flash | 11.6 MB | 15.7 MB |
| PSRAM, at most | 10.5 MB | 18.3 MB |
| One long reply, measured on the board | 28.0 s of speech, made in 29.4 s | 28.8 s, made in 32.2 s |
| Its first sound, after its text | 0.9 s | 4.0 s |
| Its pauses waiting for speech, in all | 1.0 s | 3.1 s |
| Internal RAM free, least seen | 15 KB, while connecting | 85 KB |

The English reply was with `p4_tts` 0.1.3, whose English is the same as 0.2.0's; the Japanese one with 0.2.0,
and the wake word on. A Japanese reply of 13.0 s, made in 12.5 s, had no pauses.

Speech needs both cores, which it shares with the display, Wi-Fi and audio: beside them it's made at about the
speed it's played, and long replies pause between phrases while the next one is made, the more so in Japanese.

The voice loads after the display and audio are up. A reply before that, or on a board without the models or
with too little free memory, shows as silent captions, as in a build without speech; the log (`muse_p4_tts`)
says why. An update over the air doesn't change the partition table, so switch to a speech build over USB.

### The voice's partitions

`p4_tts` reads each language's models from two data partitions, which it finds by name. They're added to
`partitions_muse.csv`'s; pairing, settings and installed apps keep their place in every table:

| Language | Partition | Offset | Size | Holds |
|---|---|---|---|---|
| English | `lk_text` | `0xA30000` | 4 MB | Text to phonemes. Read in place, so it must lie in the first 16 MB |
| English | `lk_7m` | `0x1000000` | 7.5 MB | The voice |
| Japanese | `ch_tts` | `0x1000000` | 5 MB | The voices, yamato and mio |
| Japanese | `ch_yomi` | `0x1500000` | 11 MB | Readings and accents |

- **Japanese** only adds partitions, above 16 MB: what the board holds stays.
- **English** puts `lk_text` where `files` was, so **the files saved on the board are lost**, on the way to
  English and on the way back. `files` is then at `0xE30000`, with 1.8 MB, in place of `mg_queue`.
- `lk_7m` and `ch_tts` share an address, so run `models` again after changing the language.
- An unpair or a change of owner keeps the four partitions (`MUSE_KEEP_PARTITIONS` in
  `components/muse/muse_owner_keys.h`), and an update over the air doesn't touch them.

Another board needs an ESP32-P4 with room for the same partitions in its table, and for Japanese 32 MB of PSRAM.
The component's [README](https://components.espressif.com/components/fpt/p4_tts) has its requirements.

### Writing the voice

`tools/muse/board.sh models p4lcd43 [port]` runs `p4_tts`'s own `models.py`, which the build leaves in
`p4_tts_tools/` in its build directory. It needs [uv](https://docs.astral.sh/uv/) and a build of the same
options, and it:

1. takes the language and the partitions' addresses from the build;
2. downloads that language's models from Hugging Face, pinned by revision and SHA-256, to `~/.cache/muse-p4-tts`
   (`MUSE_P4TTS_MODELS` names another directory), and converts the Japanese ones to 8 bits;
3. compares each partition with its model, and writes only those that differ. It writes nothing else.

Writing took 5 to 7 minutes here. If the serial link drops, run it again: a finished partition is skipped.
To check the board without writing:

```sh
B=$(tools/muse/board.sh dir p4lcd43)            # with the same MUSE_* options
uv run "$B/p4_tts_tools/models.py" verify --build "$B" --port PORT --models ~/.cache/muse-p4-tts
```

### Licences

The component is Apache-2.0 and includes MIT code. The models have their own terms: the English
voice has conditions for commercial use and an audio watermark that must stay, and its text data (CC BY 4.0)
requires the credit "Leokani G2P by Milliwatt Labs (milliwattlabs.com)". The Japanese models are Apache-2.0.
Read the component's `NOTICE.md` before you share a device or an image that holds them.

## C6 coprocessor

As on the 3.5, the C6 needs an ESP-Hosted 2.12 slave with Wi-Fi and BLE over SDIO: see
[the 3.5's C6 notes](waveshare-p4-lcd35.md#c6-coprocessor) for the update. The C6's own UART and IO9 are on
header P1 (TX, RX, IO9, GND).

We updated a C6 that reported 0.0.0 this way, with the example's partition method: the 2.12.13 image goes
in `components/ota_partition/slave_fw_bin/`, the example is built with the same ESP-Hosted SDIO settings as
the overlay (slot 1, 4-bit, reset GPIO54) and `esp_hosted` pinned to 2.12.13, and the P4 sends the image on
its next boot. Flash Muse again afterwards; the example's app overwrites Muse's NVS partition, so erase it
(`esptool erase-region 0x11000 0xC000`) before the reflash.

## Still to check on hardware

- The battery voltage against a meter.
- Backlight enable on GPIO33 (through R32, which Waveshare's code doesn't drive).
