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

"""Settings > Chat's side chats, under ASan/UBSan: the settings store's half (muse_settings.c, whole) against fake NVS
and tasks (tests/muse_chat_settings_harness.c)."""
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest
sys.path.insert(0, str(Path(__file__).resolve().parent))   # its helpers, also when run from esp32/ as tests.<module>
from host_child import run_child  # noqa: E402
from host_sanitizers import sanitizer_flags  # noqa: E402
from test_muse_ptt_ui import FAKE_HEADERS, LINK_GC  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
MUSE = ROOT / 'components/muse'


class SideChatSettings(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        stage = Path(cls.tmp.name)
        for source in MUSE.glob('*.h'):
            shutil.copyfile(source, stage / source.name)
        shutil.copyfile(MUSE / 'muse_settings.c', stage / 'muse_settings.c')
        shutil.copyfile(ROOT / 'tests/muse_ptt_ui_fakes.h', stage / 'muse_ptt_ui_fakes.h')
        for name in FAKE_HEADERS:
            p = stage / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text('#include "muse_ptt_ui_fakes.h"\n')
        (stage / 'sdkconfig.h').write_text('#define CONFIG_MUSE_DEFAULT_VOLUME 20\n')
        cls.binary = stage / 'chat_settings'
        result = subprocess.run(
            [*shlex.split(os.environ.get('CC', 'cc')), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
             '-Wno-unused-parameter', '-Wno-unused-function', '-ffunction-sections', '-fdata-sections', *LINK_GC,
             *sanitizer_flags(), '-include', str(ROOT / 'tests/host_compat.h'), '-I', str(stage),
             str(ROOT / 'tests/muse_chat_settings_harness.c'), '-o', str(cls.binary)],
            capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)

    def run_mode(self, mode):
        result = run_child([str(self.binary), str(mode)], capture_output=True, text=True, timeout=120,
                           env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0:halt_on_error=1'})
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.strip(), 'ok')

    def test_ids_read_from_flash_are_checked_before_they_reach_a_request(self):
        self.run_mode(0)

    def test_a_choice_in_settings_is_stored_before_it_returns(self):
        self.run_mode(1)

    def test_the_sessions_replacement_takes_effect_at_once_and_is_stored_off_its_task(self):
        self.run_mode(2)

    def test_a_chat_chosen_meanwhile_is_not_replaced(self):
        self.run_mode(3)

    def test_the_last_choice_is_the_one_stored(self):
        self.run_mode(4)

    def test_without_a_task_the_replacement_holds_for_this_boot_and_the_next_tries_again(self):
        self.run_mode(5)

    def test_an_owner_change_drops_the_side_chats(self):
        self.run_mode(6)


if __name__ == '__main__':
    unittest.main()
