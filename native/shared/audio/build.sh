#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
output="$1"
mkdir -p "$output/audio-objects"
sources=("$root/audio_trim.c" "$root/audio_upload.c" "$root/vendor/libfvad/src/"*.c
         "$root/vendor/libfvad/src/signal_processing/"*.c "$root/vendor/libfvad/src/vad/"*.c)
while IFS= read -r source; do sources+=("$root/vendor/opus/$source"); done < "$root/vendor/opus/sources.txt"
objects=()
for source in "${sources[@]}"; do
  relative="${source#"$root/"}"
  object="$output/audio-objects/${relative//\//_}.o"
  "${CC:-cc}" -std=c11 -O2 -fPIC -Wall -Wextra ${CFLAGS:-} \
    -DHAVE_CONFIG_H -I"$root/include" -I"$root/vendor/libfvad/include" \
    -I"$root/vendor/opus" -I"$root/vendor/opus/include" -I"$root/vendor/opus/celt" \
    -I"$root/vendor/opus/silk" -I"$root/vendor/opus/silk/float" -c "$source" -o "$object"
  objects+=("$object")
done
rm -f "$output/libgivoice_audio.a"
"${AR:-ar}" rcs "$output/libgivoice_audio.a" "${objects[@]}"
