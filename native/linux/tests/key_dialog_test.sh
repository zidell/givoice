#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/../../.." && pwd)"
cd "$root"
out="${GIVOICE_BUILD_DIR:-$root/dist-native/linux}"
packages=(gtk+-3.0 ayatana-appindicator3-0.1 libpulse-mainloop-glib libpulse-simple libcurl json-glib-1.0 gio-unix-2.0)
read -r -a flags <<< "$(pkg-config --cflags --libs "${packages[@]}")"
"${CC:-cc}" -std=c11 -O1 -ffunction-sections -fdata-sections -Wl,--gc-sections -I"$out" \
    -Inative/shared/audio/include native/linux/tests/key_dialog_test.c \
    native/linux/src/{core,settings,portal,output,overlay}.c native/linux/vendor/tomlc17/tomlc17.c \
    "$out/libgivoice_audio.a" "$out/realtime/release/libgivoice_realtime.a" -ldl -pthread "${flags[@]}" -lm -o "$out/key-dialog-test"
runtime=$(mktemp -d)
export NO_AT_BRIDGE=1 G_DEBUG=fatal-criticals XDG_RUNTIME_DIR="$runtime" XDG_CONFIG_HOME="$runtime" GDK_BACKEND=broadway BROADWAY_DISPLAY=:17
broadwayd --unixsocket="$runtime/http" "$BROADWAY_DISPLAY" >/dev/null &
server=$!
trap 'kill "$server" 2>/dev/null || true; wait "$server" || true; rm -r "$runtime"' EXIT
for i in {1..100}; do
    [[ -S "$runtime/broadway17.socket" ]] && break
    sleep 0.01
done
dbus-run-session -- "$out/key-dialog-test"
