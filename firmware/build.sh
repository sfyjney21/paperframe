#!/usr/bin/env bash
set -euo pipefail

source_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
output_dir="${1:-$source_dir/releases/prototype}"
mkdir -p -- "$output_dir"
output_dir="$(cd -- "$output_dir" && pwd)"

scratch="$(mktemp -d /tmp/paperframe-idf.XXXXXXXX)"
trap 'rm -rf -- "$scratch"' EXIT

# ESP-IDF's build paths must be free of whitespace.
cp "$source_dir"/{CMakeLists.txt,sdkconfig.defaults,partitions.csv,dependencies.lock} "$scratch/"
cp -R "$source_dir/main" "$scratch/main"

if [[ -f "$source_dir/sdkconfig.local" ]]; then
  printf '\n' >> "$scratch/sdkconfig.defaults"
  cat "$source_dir/sdkconfig.local" >> "$scratch/sdkconfig.defaults"
fi

python_cmd="${PAPERFRAME_PYTHON:-python3}"
font="${PAPERFRAME_FONT:-}"
if [[ -z "$font" ]]; then
  font="$source_dir/.cache/NotoSerifSC.ttf"
  font_sha256="050080d9255a86808f2945bffac582b31ef32bc36411ce29563b4961670c66f9"
  font_url="https://raw.githubusercontent.com/google/fonts/2e61f4355afd22b801791b0df176065082423b87/ofl/notoserifsc/NotoSerifSC%5Bwght%5D.ttf"
  if [[ ! -f "$font" ]] || [[ "$(shasum -a 256 "$font" | cut -d ' ' -f 1)" != "$font_sha256" ]]; then
    curl --fail --location --retry 2 --max-time 300 "$font_url" -o "$scratch/NotoSerifSC.ttf"
    printf '%s  %s\n' "$font_sha256" "$scratch/NotoSerifSC.ttf" | shasum -a 256 -c -
    mkdir -p "$source_dir/.cache"
    cp "$scratch/NotoSerifSC.ttf" "$font"
  fi
fi
"$python_cmd" "$source_dir/tools/rasterize_weather_font.py" "$font" \
  "$scratch/main/weather_font.h" --calendar-output "$scratch/main/calendar_font.h"

idf.py -C "$scratch" -DIDF_TARGET=esp32c3 build
idf.py -C "$scratch" merge-bin -o "$scratch/paperframe-esp32c3.bin"
esptool --chip esp32c3 image-info "$scratch/build/paperframe.bin"
cp "$scratch/paperframe-esp32c3.bin" "$output_dir/"
(cd "$output_dir" && shasum -a 256 paperframe-esp32c3.bin > SHA256SUMS)
