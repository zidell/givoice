#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
output="${GIVOICE_BUILD_DIR:-$root/dist-native/linux}"
mkdir -p "$output"
cargo test --locked --manifest-path "$root/native/shared/realtime/Cargo.toml" --target-dir "$output/realtime"
cargo build --release --locked --manifest-path "$root/native/shared/realtime/Cargo.toml" --target-dir "$output/realtime"
bash "$root/native/shared/audio/build.sh" "$output"
settings_sources=("$root/native/linux/src/settings.c" "$root/native/linux/vendor/tomlc17/tomlc17.c")
runtime_libs=()
if [[ "${1:-}" == --paste || "${1:-}" == --desktop || "${1:-}" == --turn ]]; then
  python3 "$root/native/linux/vendor/atspi-runtime/build.py" "$output/atspi" --bridge
  runtime_libs=("$output/atspi/libatk-bridge-2.0.so.0.0.0" "$output/atspi/libatspi.so.0.0.1" '-Wl,-rpath,$ORIGIN/atspi')
fi
if [[ "${1:-}" == --kde-shortcuts ]]; then
  exec "$root/native/linux/tests/kwin_escape_test.sh" --shortcuts
fi
if [[ "${1:-}" == --kde-escape ]]; then
  exec "$root/native/linux/tests/kwin_escape_test.sh"
fi
if [[ "${1:-}" == --escape ]]; then
  exec "$root/native/linux/tests/escape_test.sh"
fi
if [[ "${1:-}" == --paste || "${1:-}" == --turn ]]; then
  fixture=paste_smoke
  artifact=paste-smoke
  if [[ "${1:-}" == --turn ]]; then fixture=turn_test; artifact=turn-test; fi
  read -r -a paste_cflags <<< "$(pkg-config --cflags atspi-2 gtk+-3.0 ayatana-appindicator3-0.1 libpulse-mainloop-glib libpulse-simple libcurl json-glib-1.0 gio-unix-2.0)"
  read -r -a paste_libs <<< "$(pkg-config --libs gtk+-3.0 ayatana-appindicator3-0.1 libpulse-mainloop-glib libpulse-simple libcurl json-glib-1.0 gio-unix-2.0)"
  python3 "$root/native/linux/embed_sounds.py" "$output/sounds.h"
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${paste_cflags[@]}" -I"$output" \
    "$root/native/linux/tests/$fixture.c" "$root/native/linux/src/core.c" "${settings_sources[@]}" "$output/libgivoice_audio.a" \
    "$root/native/linux/src/portal.c" "$root/native/linux/src/output.c" "$root/native/linux/src/overlay.c" \
    -o "$output/$artifact" "$output/realtime/release/libgivoice_realtime.a" -ldl -pthread ${LDFLAGS:-} "${paste_libs[@]}" "${runtime_libs[@]}" -lm
  exec "$output/$artifact"
fi
if [[ "${1:-}" == --input ]]; then
  read -r -a input_cflags <<< "$(pkg-config --cflags gtk+-3.0 gio-unix-2.0)"
  read -r -a input_libs <<< "$(pkg-config --libs gtk+-3.0 gio-unix-2.0)"
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${input_cflags[@]}" \
    -I"$root/native/linux/src" "$root/native/linux/tests/input_smoke.c" \
    "$root/native/linux/src/portal.c" -o "$output/input-smoke" ${LDFLAGS:-} "${input_libs[@]}"
  exec "$output/input-smoke" "${@:2}"
fi
"${CC:-cc}" -shared -o "$output/libgivoice_audio_test.so" -Wl,--whole-archive "$output/libgivoice_audio.a" -Wl,--no-whole-archive -lm
python3 "$root/native/shared/audio/tests/trim_test.py" "$output/libgivoice_audio_test.so" "$root/native/shared/audio/tests/data/speech16.wav"
read -r -a cflags <<< "$(pkg-config --cflags gio-2.0 libcurl json-glib-1.0)"
read -r -a libs <<< "$(pkg-config --libs gio-2.0 libcurl json-glib-1.0)"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${cflags[@]}" -I"$root/native/linux/src" \
  "$root/native/linux/tests/core_test.c" "$root/native/linux/src/core.c" "${settings_sources[@]}" "$output/libgivoice_audio.a" -o "$output/core-test" ${LDFLAGS:-} "${libs[@]}" -lm
"$output/core-test"

"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${cflags[@]}" -I"$root/native/linux/src" \
  '-DGIVOICE_TEST_ENDPOINT=g_getenv("GIVOICE_TEST_ENDPOINT")' \
  "$root/native/linux/tests/transcribe_fixture.c" "$root/native/linux/src/core.c" "${settings_sources[@]}" "$output/libgivoice_audio.a" -o "$output/transcribe-fixture" ${LDFLAGS:-} "${libs[@]}" -lm
python3 "$root/native/linux/tests/http_test.py" "$output/transcribe-fixture"
if [[ "${1:-}" == --desktop ]]; then
  read -r -a desktop_cflags <<< "$(pkg-config --cflags atspi-2 gtk+-3.0 ayatana-appindicator3-0.1 libpulse-mainloop-glib libpulse-simple libcurl json-glib-1.0 gio-unix-2.0)"
  read -r -a desktop_libs <<< "$(pkg-config --libs gtk+-3.0 ayatana-appindicator3-0.1 libpulse-mainloop-glib libpulse-simple libcurl json-glib-1.0 gio-unix-2.0)"
  python3 "$root/native/linux/embed_sounds.py" "$output/sounds.h"
  "${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${desktop_cflags[@]}" -I"$output" \
    "$root/native/linux/tests/desktop_smoke.c" "$root/native/linux/src/core.c" "${settings_sources[@]}" "$output/libgivoice_audio.a" "$root/native/linux/src/portal.c" "$root/native/linux/src/output.c" "$root/native/linux/src/overlay.c" \
    -o "$output/desktop-smoke" "$output/realtime/release/libgivoice_realtime.a" -ldl -pthread ${LDFLAGS:-} "${desktop_libs[@]}" "${runtime_libs[@]}" -lm
  "$output/desktop-smoke"
fi
read -r -a portal_cflags <<< "$(pkg-config --cflags gio-unix-2.0)"
read -r -a portal_libs <<< "$(pkg-config --libs gio-unix-2.0)"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${portal_cflags[@]}" -I"$root/native/linux/src" \
  "$root/native/linux/tests/portal_test.c" "$root/native/linux/src/portal.c" -o "$output/portal-test" ${LDFLAGS:-} "${portal_libs[@]}"
"$output/portal-test"

"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${portal_cflags[@]}" \
  "$root/native/linux/tests/ibus_shortcut_test.c" -o "$output/ibus-shortcut-test" ${LDFLAGS:-} "${portal_libs[@]}"
"$output/ibus-shortcut-test"

"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic "$root/native/linux/tests/spectrum_test.c" -o "$output/spectrum-test" -lm
"$output/spectrum-test"
read -r -a overlay_cflags <<< "$(pkg-config --cflags gtk+-3.0)"
read -r -a overlay_libs <<< "$(pkg-config --libs gtk+-3.0)"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${overlay_cflags[@]}" \
  "$root/native/linux/tests/overlay_test.c" -o "$output/overlay-test" ${LDFLAGS:-} "${overlay_libs[@]}" -lm
"$output/overlay-test" "$output/widget-preview.png" "$output/widget-minimal-preview.png"
read -r -a output_cflags <<< "$(pkg-config --cflags gio-2.0 libpulse-mainloop-glib libpulse-simple)"
read -r -a output_libs <<< "$(pkg-config --libs gio-2.0 libpulse-mainloop-glib libpulse-simple)"
python3 "$root/native/linux/embed_sounds.py" "$output/sounds.h"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${output_cflags[@]}" -I"$output" \
  "$root/native/linux/tests/output_lifecycle_test.c" -o "$output/output-lifecycle-test" ${LDFLAGS:-} "${output_libs[@]}" -lm
"$output/output-lifecycle-test"
"${CC:-cc}" -std=c11 -O2 -Wall -Wextra -Wpedantic ${CFLAGS:-} "${portal_cflags[@]}" \
  "$root/native/linux/tests/clipboard_lifecycle_test.c" -o "$output/clipboard-lifecycle-test" ${LDFLAGS:-} "${portal_libs[@]}"
"$output/clipboard-lifecycle-test"

# Test the actual settings form without touching the user's display or clipboard.
if command -v broadwayd >/dev/null && command -v dbus-run-session >/dev/null; then
  bash "$root/native/linux/tests/key_dialog_test.sh"
else
  echo 'SKIP: key dialog test requires broadwayd and dbus-run-session'
fi
