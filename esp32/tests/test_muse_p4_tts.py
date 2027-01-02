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

"""Replies spoken on the ESP32-P4 (components/muse_p4_tts): the provider on a
fake p4_tts (muse_p4_tts_harness.c), the partition tables that hold the
voices, and the overlays and board.sh options that choose them."""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_sanitizers import sanitizer_flags  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MB = 1024 * 1024

STUBS = {
    "sdkconfig.h": "",
    "esp_err.h": """#pragma once
typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NOT_FOUND 0x105
static inline const char *esp_err_to_name(esp_err_t e) { (void)e; return "error"; }
""",
    "esp_heap_caps.h": """#pragma once
#include <stddef.h>
#define MALLOC_CAP_INTERNAL 1
static inline size_t heap_caps_get_free_size(int caps) { return (size_t)caps; }
static inline size_t heap_caps_get_minimum_free_size(int caps) { return (size_t)caps; }
""",
    "esp_log.h": """#pragma once
#include <stdio.h>
#define ESP_LOGI(tag, ...) ((void)(tag), (void)snprintf(NULL, 0, __VA_ARGS__))
#define ESP_LOGE ESP_LOGI
""",
    "esp_timer.h": "#pragma once\n#include <stdint.h>\nstatic inline int64_t esp_timer_get_time(void) { return 0; }\n",
    "freertos/FreeRTOS.h": """#pragma once
#include <stdint.h>
typedef int BaseType_t;
typedef unsigned UBaseType_t;
#define pdPASS 1
#define pdFAIL 0
""",
    "freertos/task.h": """#pragma once
typedef void (*TaskFunction_t)(void *);
typedef void *TaskHandle_t;
BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out);
void vTaskDelete(TaskHandle_t task);
""",
    # What muse_p4_tts.c uses of fpt/p4_tts 0.2.3's p4_tts.h.
    "p4_tts.h": """#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#define P4_TTS_RATE 24000
typedef enum { P4_TTS_IDLE, P4_TTS_RUNNING, P4_TTS_DONE, P4_TTS_FAILED } p4_tts_state_t;
typedef struct {
    uint32_t audio_ms, synth_ms, text_ms, first_text_ms, first_pcm_ms, first_read_ms, underruns, hold_ms, gap_ms;
} p4_tts_stats_t;
typedef struct p4_tts_engine p4_tts_engine_t;
extern const p4_tts_engine_t p4_tts_english;
#define P4_TTS_ENGINE (&p4_tts_english)
esp_err_t p4_tts_init(const p4_tts_engine_t *engine);
bool p4_tts_start(const char *text);
size_t p4_tts_read(uint8_t *buf, size_t len);
p4_tts_state_t p4_tts_state(void);
void p4_tts_cancel(void);
void p4_tts_stats(p4_tts_stats_t *out);
""",
}

# What fpt/p4_tts 0.2.3 needs: each partition's bytes (its README.md).
MODELS = {"en": {"lk_text": 4158116, "lk_7m": 7406356}, "ja": {"ch_tts": 4869584, "ch_yomi": 10824720}}


def number(text):
    return int(text[:-1]) * MB if text.endswith("M") else int(text, 0)


def table(name):
    """LABEL: (type, subtype, offset, size)"""
    rows = [[c.strip() for c in line.split(",")] for line in (ROOT / name).read_text().splitlines()
            if line.strip() and not line.startswith("#")]
    return {r[0]: (r[1], r[2], number(r[3]), number(r[4])) for r in rows}


class Provider(unittest.TestCase):
    def test_provider(self):
        with tempfile.TemporaryDirectory() as tmp:
            for name, text in STUBS.items():
                path = Path(tmp, name)
                path.parent.mkdir(exist_ok=True)
                path.write_text(text)
            binary = Path(tmp, "harness")
            subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", *sanitizer_flags(),
                            "-I", tmp, "-I", str(ROOT / "components/muse"),
                            "-I", str(ROOT / "components/muse_p4_tts/include"),
                            str(ROOT / "components/muse_p4_tts/muse_p4_tts.c"),
                            str(ROOT / "tests/muse_p4_tts_harness.c"), "-o", str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual((result.returncode, result.stdout), (0, "ok\n"), result.stderr)


class Tables(unittest.TestCase):
    def test_the_voices_fit(self):
        muse = table("partitions_muse.csv")
        for language, models in MODELS.items():
            with self.subTest(language=language):
                parts = table(f"partitions_muse_p4_tts_{language}.csv")
                end = 0
                for label, (_, _, offset, size) in sorted(parts.items(), key=lambda p: p[1][2]):
                    self.assertGreaterEqual(offset, end, label)
                    end = offset + size
                self.assertLessEqual(end, 32 * MB)
                for label, size in models.items():
                    self.assertEqual(parts[label][0], "data")
                    self.assertGreaterEqual(parts[label][3], size + 16, label)
                # The rest is partitions_muse.csv's: a gadget reflashed over USB, either way, keeps what it holds,
                # and an owner change finds the owner's files where they were.
                self.assertEqual({k: v for k, v in parts.items() if k not in models}, muse)

    def test_an_owner_change_keeps_the_voices(self):
        header = (ROOT / "components/muse/muse_owner_keys.h").read_text()
        keep = header[header.index("#define MUSE_KEEP_PARTITIONS"):]
        for models in MODELS.values():
            for label in models:
                self.assertIn(f'"{label}"', keep)


class Builds(unittest.TestCase):
    def test_p4_tts_is_pinned_exact(self):
        # dependencies.lock isn't committed, and board.sh models runs a tool of its.
        self.assertRegex((ROOT / "components/muse_p4_tts/idf_component.yml").read_text(),
                         r'fpt/p4_tts:\n    version: "==\d+\.\d+\.\d+"\n')

    def test_speech_needs_the_voice_session_and_both_cores(self):
        depends = re.search(r"^    depends on (.*)$", (ROOT / "components/muse_p4_tts/Kconfig").read_text(), re.M)[1]
        self.assertEqual(set(depends.split(" && ")),
                         {"MUSE_VOICE_SESSION", "IDF_TARGET_ESP32P4", "SPIRAM", "!FREERTOS_UNICORE"})

    def test_overlays_choose_a_language_and_its_table(self):
        for language, option in (("en", "ENGLISH"), ("ja", "JAPANESE")):
            text = (ROOT / f"devices/sdkconfig.muse-p4-tts-{language}").read_text()
            for line in ("CONFIG_MUSE_P4_TTS=y", f"CONFIG_P4_TTS_LANGUAGE_{option}=y", "CONFIG_ESPTOOLPY_FLASHSIZE_32MB=y",
                         f'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions_muse_p4_tts_{language}.csv"'):
                self.assertRegex(text, re.compile(f"^{re.escape(line)}$", re.M))

    def board_sh(self, *args, **options):
        """board.sh in a scratch tree, with an idf.py, a python and a uv that say what they were asked."""
        tmp = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, tmp)
        script = Path(tmp, "esp32/tools/muse/board.sh")
        script.parent.mkdir(parents=True)
        shutil.copyfile(ROOT / "tools/muse/board.sh", script)
        commands = Path(tmp, "bin")
        commands.mkdir()
        for name, does in (("idf.py", "mkdir -p managed_components/fpt__p4_tts/tools && "
                                      "touch managed_components/fpt__p4_tts/tools/models.py"),
                           ("python", "echo /dev/fake"), ("uv", 'echo "uv $*"')):
            (commands / name).write_text(f"#!/bin/sh\n{does}\n")
            (commands / name).chmod(0o755)
        env = {"PATH": f"{commands}:{os.environ['PATH']}", "HOME": tmp, **options}
        results = [subprocess.run(["bash", str(script), *a.split()], env=env, capture_output=True, text=True) for a in args]
        return results, Path(tmp, "esp32")

    def test_models_writes_the_voice_with_the_tool_the_build_left(self):
        (early, build, models), root = self.board_sh("models p4lcd43", "build p4lcd43", "models p4lcd43", MUSE_P4TTS_JA="1")
        self.assertEqual(early.returncode, 1)
        self.assertIn("build it first", early.stderr)
        self.assertEqual(build.returncode, 0, build.stderr)
        self.assertFalse((root / "managed_components").exists())
        self.assertEqual(models.returncode, 0, models.stderr)
        b = "build-muse-waveshare-p4-lcd43-p4tts-ja"
        self.assertEqual(models.stdout, f"uv run {b}/p4_tts_tools/models.py flash --build {b} --port /dev/fake "
                                        f"--models {root.parent}/.cache/muse-p4-tts\n")

    def test_board_sh_refuses_what_cannot_work(self):
        for args, options, why in (("build p4lcd35", {"MUSE_P4TTS_EN": "1"}, "32 MB of flash"),
                                   ("build p4lcd43", {"MUSE_P4TTS_EN": "1", "MUSE_P4TTS_JA": "1"}, "one language"),
                                   ("models p4lcd43", {}, "models needs")):
            with self.subTest(args=args, options=options):
                (result,), _ = self.board_sh(args, **options)
                self.assertEqual(result.returncode, 2)
                self.assertIn(why, result.stderr)


if __name__ == "__main__":
    unittest.main()
