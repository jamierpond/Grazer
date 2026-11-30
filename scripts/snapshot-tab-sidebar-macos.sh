#!/usr/bin/env bash
# Saves Grazer --snapshot PNGs of the tab sidebar at window shapes from
# ultrawide down to a narrow portrait window, with the cursor moved, a visual
# selection, and a search being typed, so its width, truncation and marks can
# be looked at without pressing keys.
#
#   scripts/snapshot-tab-sidebar-macos.sh <output-dir>
set -euo pipefail

output_dir=${1:?usage: snapshot-tab-sidebar-macos.sh <output-dir>}
repo_root=$(cd "$(dirname "$0")/.." && pwd)
grazer="$repo_root/build/Grazer.app/Contents/MacOS/Grazer"
sizes=(3440x1440 1400x900 900x1000 480x900)
urls=(
    https://example.com/
    "https://en.wikipedia.org/wiki/Vim_(text_editor)"
    "https://en.wikipedia.org/wiki/List_of_longest_English_words_with_one_syllable_and_other_curiosities"
    https://www.iana.org/
)

mkdir -p "$output_dir"

for size in "${sizes[@]}"; do
    "$grazer" --snapshot "$output_dir/cursor-$size.png" --size "$size" --sidebar-keys "g g j" "${urls[@]}"
done

"$grazer" --snapshot "$output_dir/visual-1400x900.png" --size 1400x900 --sidebar-keys "g g j V j" "${urls[@]}"
"$grazer" --snapshot "$output_dir/search-1400x900.png" --size 1400x900 --sidebar-keys "/ V i" "${urls[@]}"
"$grazer" --snapshot "$output_dir/closed-1400x900.png" --size 1400x900 --sidebar-keys "g g d d" "${urls[@]}"
