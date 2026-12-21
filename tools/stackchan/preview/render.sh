#!/bin/bash
# Native LVGL simulator on macOS, without USB or a device.
set -eu
src="$(cd "$(dirname "$0")" && pwd)"
project="$(cd "$src/../../.." && pwd)"
board="$project/main/boards/m5stack-core-s3"
work="$project/build/stackchan-preview"
mkdir -p "$work"
cd "$work"
if [ ! -d lvgl ]; then cp -R "$project/managed_components/lvgl__lvgl" lvgl; fi
cmake -S lvgl -B out -G Ninja -DLV_BUILD_CONF_PATH="$src/lv_conf.h" \
    -DCONFIG_LV_BUILD_DEMOS=OFF -DCONFIG_LV_BUILD_EXAMPLES=OFF \
    -DCONFIG_LV_USE_THORVG_INTERNAL=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build out --target lvgl -j 8
flags=(-Ilvgl -I"$board" -I. -DLV_KCONFIG_IGNORE -DLV_LVGL_H_INCLUDE_SIMPLE "-DLV_CONF_PATH=\"$src/lv_conf.h\"")
clang "${flags[@]}" -c "$project/managed_components/78__xiaozhi-fonts/src/font_puhui_20_4.c" -o puhui.o
sed -n '/^namespace shizhou_avatar {/,/^}  \/\/ namespace shizhou_avatar/p' "$board/m5stack_core_s3.cc" > avatar.h
clang++ -std=c++17 "${flags[@]}" "$src/render.cc" puhui.o out/lib/liblvgl.a -lz -o render
./render < "$src/samples.txt"
python3 "$src/pack.py" "$work" "$work/index.html"
