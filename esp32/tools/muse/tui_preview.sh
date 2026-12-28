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

# Draws the text-mode UI's face (CONFIG_MUSE_UI_TEXT) in a row of its states with
# the firmware's own drawing code and writes the picture: tui_preview.sh [OUT.ppm [LOOK.txt]]
# (default ./tui_preview.ppm). LOOK.txt: a script of the pet's look (tui/muse_tui_skin.h),
# run before drawing. Needs a C compiler; no ESP-IDF, no board.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
M="$HERE/components/muse"
OUT="${1:-tui_preview.ppm}"
SCRIPT="${2:-}"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
: > "$TMP/sdkconfig.h"
: > "$TMP/lvgl.h"
${CC:-cc} -O1 -w -I"$TMP" -I"$M/tui" -include "$M/tui/muse_tui_lvgl_font.h" -DCONFIG_MUSE_CJK_FONT=1 \
    -DCONFIG_MUSE_UI_TEXT_ZH_TW=1 "$HERE/tools/muse/tui_preview.c" "$M/tui/muse_tui_draw.c" "$M/tui/muse_tui_font.c" "$M/tui/muse_tui_skin.c" \
    "$M/tui/muse_tui_font_24.c" "$M/fonts/muse_font_cjk_16.c" -o "$TMP/preview"
"$TMP/preview" "$OUT" $SCRIPT
echo "wrote $OUT"
