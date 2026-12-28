#!/usr/bin/env bash
# Draws the controller's screens on this computer. ./render.sh [folder for the pictures]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; m="$here/../../controller/main"; out="${1:-$here/out}"; mkdir -p "$out"
panel="${NUVOXEL_PANEL_DIR:-$HOME/git/nuvoxel-panel}"
lv="${FILLA_PANEL_COMPONENT_CACHE:-$HOME/git/mmkeypad-oss/firmware-idf/managed_components}/lvgl__lvgl"
o="$here/obj"; mkdir -p "$o"
f="-O1 -w -DLV_CONF_SKIP -DLV_COLOR_DEPTH=24 -DLV_USE_TINY_TTF=1 -DLV_USE_STDLIB_MALLOC=1 -DLV_USE_STDLIB_STRING=1 -DLV_USE_STDLIB_SPRINTF=1 -DLV_USE_DRAW_SW_ASM=0 -I$lv -I$m -I$panel/main -I$here/../../common"
if [ ! -f "$o/liblvgl.a" ]; then
    find "$lv/src" -name '*.c' | (cd "$o" && xargs -P 8 -n 24 cc $f -c)
    ar rcs "$o/liblvgl.a" "$o"/*.o
fi
cc $f -g "$here/ui_test.c" "$panel/main/fonts/mmk_roboto.c" "$o/liblvgl.a" -lm -o "$o/ui"
"$o/ui" "$out"
