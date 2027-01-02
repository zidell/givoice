#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
version="${GIVOICE_VERSION:-0.1.2}"
if [[ ! "$version" =~ ^[0-9][0-9A-Za-z.+~-]*$ ]]; then echo 'Invalid Debian version' >&2; exit 1; fi
arch="$(dpkg --print-architecture)"
"$root/native/linux/build.sh"
output="${GIVOICE_BUILD_DIR:-$root/dist-native/linux}"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
install -Dm755 "$output/givoice" "$stage/usr/bin/givoice"
mkdir -p "$stage/usr/lib/givoice/atspi"
find "$output/atspi" -maxdepth 1 -type f ! -name '.*' ! -name '*.log' -exec cp -p {} "$stage/usr/lib/givoice/atspi/" \;
for lib in libatspi libatk-bridge-2.0; do
  target=$(basename "$(find "$stage/usr/lib/givoice/atspi" -maxdepth 1 -name "$lib.so.0.*" -type f | head -n 1)")
  ln -sfn "$target" "$stage/usr/lib/givoice/atspi/$lib.so.0"
done
install -Dm644 "$root/native/linux/com.videostew.givoice.desktop" "$stage/usr/share/applications/com.videostew.givoice.desktop"
for file in extension.js metadata.json; do
  install -Dm644 "$root/native/linux/gnome-extension/$file" "$stage/usr/share/gnome-shell/extensions/givoice-escape@videostew.com/$file"
done
install -Dm644 "$root/docs/readme.txt" "$stage/usr/share/doc/givoice/readme.txt"
install -Dm644 "$root/native/shared/audio/THIRD_PARTY_NOTICES.txt" "$stage/usr/share/doc/givoice/audio-licenses.txt"
install -Dm644 "$root/native/linux/README.md" "$stage/usr/share/doc/givoice/linux-readme.md"
install -Dm644 "$root/native/linux/vendor/tomlc17/LICENSE" "$stage/usr/share/doc/givoice/tomlc17-LICENSE"
install -Dm644 "$root/LICENSE" "$stage/usr/share/doc/givoice/copyright"
install -Dm644 "$root/LICENSE.GPL-3.0" "$stage/usr/share/doc/givoice/LICENSE.GPL-3.0"
mkdir -p "$stage/DEBIAN"
cat > "$stage/DEBIAN/control" <<CONTROL
Package: givoice
Version: $version
Architecture: $arch
Maintainer: zidell <zidell@users.noreply.github.com>
Section: sound
Priority: optional
Depends: libgtk-3-0t64, libglib2.0-0t64 (>= 2.74), libayatana-appindicator3-1, libpulse0, libpulse-mainloop-glib0, libcurl4t64, libjson-glib-1.0-0
Recommends: xdg-desktop-portal, xdg-desktop-portal-gnome, xdg-desktop-portal-kde, gnome-shell-extension-appindicator, xwayland, iso-codes
Description: Native voice input for the Ubuntu desktop
 Records microphone audio, transcribes it with OpenAI, ElevenLabs or Groq,
 and pastes text into the active application using desktop portals.
CONTROL
dpkg-deb --root-owner-group --build "$stage" "$output/Givoice-ubuntu-$arch.deb"
