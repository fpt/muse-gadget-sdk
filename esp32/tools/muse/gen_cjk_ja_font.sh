#!/bin/sh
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

# Regenerates components/muse/fonts/muse_font_cjk_ja_16.c: Noto Sans JP
# Medium at 16 px, 4 bpp, for CJK punctuation, kana, the 2965 kanji of
# JIS X 0208 level 1 and the fullwidth forms. Japanese only: no hanzi outside
# that set and no Hangul. Needs curl, shasum and python3, and npx or Docker
# (lv_font_conv then runs in a node container).
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$HERE/components/muse/fonts/muse_font_cjk_ja_16.c"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

# Noto Sans JP Medium 2.004, from the noto-cjk commit gen_cjk_noto_font.sh
# uses; anything else that comes back stops the script before it writes.
COMMIT=f8d157532fbfaeda587e826d4cd5b21a49186f7c
SHA256=f396a3b57256e4515be9cb41f7aac54766d654890082a9f1b5c2451b5c093d8a
curl -fsSL -o "$TMP/noto.otf" \
    "https://github.com/notofonts/noto-cjk/raw/$COMMIT/Sans/SubsetOTF/JP/NotoSansJP-Medium.otf"
echo "$SHA256  $TMP/noto.otf" | shasum -a 256 -c - >/dev/null || {
    echo "NotoSansJP-Medium.otf: SHA-256 is not $SHA256; not writing $OUT" >&2
    exit 1
}
# JIS X 0208 level 1: rows (ku) 16-47, EUC-JP lead bytes 0xB0-0xCF.
KANJI=$(python3 -c '
cps = set()
for hi in range(0xB0, 0xD0):
    for lo in range(0xA1, 0xFF):
        try:
            cps.add(ord(bytes([hi, lo]).decode("euc_jp")))
        except UnicodeDecodeError:
            pass
print(",".join(hex(c) for c in sorted(cps)))')

set -- --font noto.otf --size 16 --bpp 4 \
    --format lvgl --lv-font-name muse_font_cjk_ja_16 --no-compress \
    -r 0x3000-0x30FF -r 0xFF00-0xFFEF -r "$KANJI" -o font.c
if command -v npx >/dev/null 2>&1; then
    (cd "$TMP" && npx -y lv_font_conv@1.5.3 "$@")
else
    docker run --rm -v "$TMP:/w" -w /w node:22-alpine npx -y lv_font_conv@1.5.3 "$@"
fi
# Noto's notice, above lv_font_conv's own header.
{ cat <<'EOF'
/*
 * Noto Sans JP Medium 2.004 from Noto Sans CJK
 * (https://github.com/notofonts/noto-cjk), an unaltered subset converted for
 * LVGL by tools/muse/gen_cjk_ja_font.sh.
 * © 2014-2021 Adobe (http://www.adobe.com/).
 * Licensed under the SIL Open Font License 1.1; see LICENSE-noto-cjk.txt.
 */

EOF
  sed -e 's|#include "lvgl/lvgl.h"|#include "lvgl.h"|' "$TMP/font.c"; } > "$OUT"
echo "wrote $OUT"
