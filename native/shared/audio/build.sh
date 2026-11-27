#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")" && pwd)"
output="$1"
mkdir -p "$output/audio-objects"
sources=("$root/audio_trim.c" "$root/vendor/libfvad/src/"*.c
         "$root/vendor/libfvad/src/signal_processing/"*.c "$root/vendor/libfvad/src/vad/"*.c)
objects=()
for source in "${sources[@]}"; do
  object="$output/audio-objects/$(basename "${source%.c}").o"
  "${CC:-cc}" -std=c11 -O2 -fPIC -Wall -Wextra ${CFLAGS:-} \
    -I"$root/include" -I"$root/vendor/libfvad/include" -c "$source" -o "$object"
  objects+=("$object")
done
"${AR:-ar}" rcs "$output/libgivoice_audio.a" "${objects[@]}"
