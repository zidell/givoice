# Givoice for Ubuntu (GNOME and KDE Plasma)

Ubuntu support is an additional native implementation alongside `native/macos`
and `native/windows`. This app is compiled C with GTK 3, Ayatana AppIndicator,
PulseAudio (including PipeWire's PulseAudio server), libcurl, and JSON-GLib.
There is no webview or bundled browser runtime.

## Build and install

Target: Ubuntu 24.04 or newer. Build packages on the oldest Ubuntu release you
intend to distribute them to. A binary built on a newer system may require newer
libraries. Ubuntu 26.04 GNOME/Wayland is the local development environment.

Download `Givoice-ubuntu-amd64.deb` from the [landing page](https://zidell.github.io/givoice),
or the package and its SHA-256 checksum from
[the latest Ubuntu release](https://github.com/zidell/givoice/releases?q=linux-v&expanded=true).
Open the downloaded package to install, or run
`sudo apt install ./Givoice-ubuntu-amd64.deb`.
The amd64 release checks for updates 10 seconds after startup and every six hours.
It stores verified executables under `$XDG_DATA_HOME/givoice/updates/linux`
(default `~/.local/share/givoice/updates/linux`). The next launch uses the newest
working version. The original DEB and its private accessibility libraries stay
installed. Upgrade the DEB to update system integration or those libraries.
All source builds require stable Rust and Cargo for streaming transcription. With a realtime model the words appear inside the recording widget while you speak and are typed once at the end.
Unversioned development builds stay on local code.

To build from source:

```sh
sudo apt install build-essential pkg-config libgtk-3-dev \
  libayatana-appindicator3-dev libpulse-dev libcurl4-openssl-dev libjson-glib-dev
sudo apt install python3 ninja-build patch patchelf libdbus-1-dev libxml2-dev \
  libx11-dev libxtst-dev libxi-dev libxres-dev
python3 native/linux/run.py --build
```

This builds and tests before installing, refuses to restart an active or
unverifiable recording/transcription/input operation, and launches the installed
app in its own transient user systemd service. It survives terminal/agent exit
without enabling login startup. Use `python3 native/linux/run.py` to start only,
or add `--restart` to restart an idle app. For builds and diagnostics without
restarting the app, use `./native/linux/build.sh --test` directly.

`install.sh` installs the binary and application launcher under `~/.local` without
root. Run **Givoice** from Ubuntu's applications menu. Closing the window keeps
the app running in the tray; choose **종료** (Quit) in the tray to exit. Ubuntu's
AppIndicator extension must be enabled to show the tray icon. Settings are also
accessible by launching the app again. Only one app instance runs per session.

Create an installable package with `./packaging/build-deb.sh`, optionally setting
`GIVOICE_VERSION`. The resulting `.deb` is in `dist-native/linux/` and can be
installed with `sudo apt install ./dist-native/linux/Givoice-ubuntu-amd64.deb`.
Ubuntu-only releases use `linux-vMAJOR.MINOR.PATCH` tags and are built on Ubuntu
24.04 in GitHub Actions before publication.

## Desktop portal setup

Install both backends when switching between GNOME and KDE Plasma:

```sh
sudo apt install xdg-desktop-portal xdg-desktop-portal-gnome xdg-desktop-portal-kde
```

Then log out and back in. Each desktop selects its own backend using its
shipped desktop-specific portal configuration. Keep both installed; a global
`portals.conf` that forces GNOME for KDE cannot supply KWin keyboard control.
KDE's GTK fallback alone supplies neither GlobalShortcuts nor RemoteDesktop.
The `.deb` recommends both backends and the local installer reports missing ones.
KDE keyboard injection resolves logical keys using the active GDK/XKB keymap
and sends portal keycodes, preserving custom modifier mappings. Chord releases
are briefly paced so asynchronous KWin/IBus handling retains their modifiers. GNOME retains
portal keysym injection.

Each desktop may ask for its own shortcut and keyboard permission on first use;
permissions granted by GNOME do not authorize KDE. The configured recording key
is retained across the switch. KDE uses its native system tray. Keyboard permission restore tokens are kept
separately for GNOME and KDE so switching cannot overwrite the other grant.
Givoice also watches the active GNOME or KDE portal backend. If that backend crashes
or restarts without sending the normal session-closed signal, stale keyboard and
global-shortcut sessions are discarded and recreated after the backend returns.
Previously granted keyboard access is restored from the desktop-specific token.

## First use

1. Enter an OpenAI (`sk-`), ElevenLabs (`sk_`) or Groq (`gsk_`) API key in Settings
   and save. Environment variables `ELEVENLABS_API_KEY`, `GROQ_API_KEY`, and
   `OPENAI_API_KEY` also work. API calls use the selected provider's account.
2. Choose one recording trigger in Settings (including **Hangul**). **키 지정**
   captures a key and closes immediately. The single **적용** button at the bottom
   saves all settings and registers a changed recording key. **닫기** discards
   unapplied edits and closes the window. The default is
   **Ctrl+Alt+Space**. The desktop's system
   dialog decides the actual binding; the app displays the returned shortcut.
3. Enable automatic paste in the same tab and accept the system keyboard-control
   permission. Only keyboard access is requested, with no screen capture. Grant
   it before recording so a permission dialog does not move the text cursor.
   Permission restoration is saved privately and requested again at launch,
   so an accepted persistent grant survives application restarts.
   If GNOME closes the keyboard session while the app is running, Givoice
   requests restoration using that saved grant and holds completed results until
   restoration finishes. Failed restoration shows the permission error. A shortcut
   press without keyboard permission requests access before recording; after
   accepting, return to the target text field and press the shortcut again.
   If permission is lost during transcription, the result is copied to the
   clipboard and Settings stays closed so the target keeps focus.
4. Focus the target text field, hold the recording shortcut, speak, then release.
   Holding it for more than a second stops recording on release; a shorter tap keeps
   recording until the next press. The recording button and tray menu always use toggle mode. Recording started from the app UI produces a
   result for manual copying on normal stop, because that UI has keyboard focus.

During toggle recording with a visible widget, plain Space
finishes the current turn, transcribes and pastes it, then starts
the next toggle recording after input finishes. `auto_send=true` also sends Enter;
`auto_send=false` keeps appending without sending. Normal stop and Space keep recording for 100 ms to capture the last syllable. The microphone disconnects before the stop or Space cue plays. The next turn starts silently.
Output muting waits until the cue ends, even when a short/empty turn restarts immediately. Within one second of typing a character, Tab, Backspace or Delete, Space goes to the editor and restarts the one-second interval.
Enter, modified Space, and hold-to-record are unaffected. Escape cancels
continuation. Empty/whitespace-only results skip input and start the next turn;
actual transcription/input errors stop continuation. The existing
GNOME Shell/KWin input integration captures Space before it reaches the target
app and retains repeats/key-up. `native/linux/test.sh --turn` checks production
turn handling with fake transcription/input and no microphone, network or desktop
key injection. `--kde-escape` also checks Space capture, Enter passthrough, and modifier bypass
in a private focused test window.

On GNOME and KDE Plasma Wayland the app uses the **GlobalShortcuts**, **RemoteDesktop** (keyboard),
and, where available, **Clipboard** desktop portals. It also works on X11 when
the desktop provides these portals. There is no root input daemon or unrestricted
keyboard hook. Permissions last for the running session. If a portal is missing
or permission is denied/revoked, record with the app button, copy the result,
and paste it manually with Ctrl+V. Older GNOME versions may lack GlobalShortcuts;
use the button/tray in that case. On GNOME 50, the bundled Givoice Escape
extension cancels recording/transcription before Escape reaches the focused app.
The native installer enables it; log out and back in once after first installation.
For a Debian package installation, enable “Givoice recording cancellation” in
Extensions after logging back in. KDE Plasma 6 can use the native KWin Escape helper below. It consumes the logical
Escape press, repeats and release during recording/transcription, including while
the recording key or other modifiers are held. Idle Escape reaches the focused app.
Other desktops require the app/tray cancel action or Escape in the main app.

The default volume for start, stop and Space cues is 100%. It uses the current output
route and respects system speaker mute. If the volume is nonzero but the chime is
silent, check the desktop's output mute and selected speaker first. Recording
output mute starts after the chime and restores the previous output state.

Settings windows stay out of the taskbar (on KDE Wayland this uses the native
KWin helper). Closing Settings returns to the tray.

Configured launches start in the tray; use the tray's Settings item or
`givoice --settings` to open the window explicitly.

On KDE Plasma 6, Right Alt and Right Ctrl use the bundled native KWin helper to
receive both press and release; the GlobalShortcuts portal cannot register bare
modifiers reliably. Hangul also uses the helper when available, before input-method
handling. Combination presets use KDE GlobalShortcuts so Super+Space does not
accidentally open the launcher. Changes update only Givoice's saved KDE binding;
the app verifies the actual assignment and reports conflicts. Capture dialogs and
changing triggers disable the previous binding; the lock screen never triggers recording.

Some Korean keyboards report the key labelled Hangul as `Alt_R` (evdev key 100,
XKB key 108). On the local GNOME desktop, a bare right-Alt portal binding emitted
presses without releases. Enabling the XKB option `korean:ralt_hangul`, preserving
the existing options, maps that physical key to Hangul for hold recording. The
local GNOME session required reloading input sources before the new map took
effect. The resulting keymap and both portal events were checked with Mutter's
keyboard session API; a short press started and stopped recording without an API
upload. The local original keyboard options are backed up in
`~/.config/givoice/keyboard-map-backup.json`.

On GNOME Wayland, IBus processes text-field keys before global shortcuts. The
Hangul engine normally consumes `Hangul` to change language, which prevents the
recording shortcut from firing while typing in a browser. While Hangul is the
recording trigger, Givoice reserves it by removing that key from the IBus
language-toggle bindings. Other toggles, including Shift+Space, stay available.
Original bindings are saved to `~/.config/givoice/ibus-shortcut-backup.ini` and
restored on exit or when selecting a different trigger. The next launch recovers
the backup after an interrupted run. Independent user preference edits are preserved.

After granting keyboard permission, `native/linux/test.sh --input` checks actual
desktop permission restoration, Korean clipboard paste, and Enter in a separate
native test entry. It aborts if that entry loses focus and sends no network messages. Use `--input --authorize` for an explicit first
keyboard permission request in the private test window.

## Features

The `linux-vMAJOR.MINOR.PATCH` release workflow builds and tests Ubuntu amd64,
packages `Givoice-ubuntu-amd64.deb` (the file name carries no version, so the
landing page links to it directly), and attaches it to that tag's GitHub Release.

This port follows the existing macOS/Windows implementation:

- Model selector with asynchronous provider model-list loading, refresh, and a
  separately remembered selection for each provider; language selector.
- Hold-or-tap recording on one shortcut, cancellation, 10/20/30/60-minute limits, and original
  start, stop, Space and limit sounds with the same 0–200% gain and limiter.
- Original 260×52 dark rounded recording widget, five animated input-level bars,
  elapsed time, all eight positions, and the original tray icon in idle/red/orange.
- Output mute while recording and restoration of the previous mute state.
- Recognition words (one per line, up to 100), ElevenLabs filler removal, ordered
  text replacements, and the same key-token grammar (`[enter]`, `[cmd+k]`, etc.).
  On Linux, `cmd` maps to Ctrl, as it does on Windows. Unknown tokens remain text.
- New recordings can start during transcription. Completed results wait until
  recording stops and are delivered in recording order. Paste segments are paced
  so an Enter/chord runs between the intended text chunks.
- Native API-key links, settings save/cancel, tray restart, logs/recordings folder,
  retry on transient failures, and recording/log retention (1 hour/1/7/30 days).
- Large OpenAI/Groq recordings split into 9-minute WAVs. Original WAVs remain on
  API failure or cancellation. Files are created with mode 0600, directories 0700.

GNOME/Wayland routes global shortcuts and keyboard input through system portals.
The shortcut picker requests a key combination; GNOME decides the final binding.
The GNOME extension handles Escape directly in Shell, independently of the
recording portal session, so changing cancellation grabs preserves a held
recording key’s release. It releases its Escape grabs when idle and retains a
cancelled Escape until key-up. GNOME’s default Escape window/panel shortcuts
are temporarily routed to cancellation without changing desktop preferences.
Run `native/linux/test.sh --escape` for a separate headless GNOME/Wayland session
that verifies held recording keys, toggle cancellation, modifier Escape,
swallowed press/release, and normal Escape delivery while idle.
The positioned non-activating widget uses GTK through Ubuntu's XWayland; it
receives no keyboard or pointer input. Its background, text, waveform and margins
follow XWayland DPI scaling and update live when the OS display scale changes.
On KDE only, the complete widget is enlarged by an additional 20%; other Linux
desktops retain their original size.
The main settings app remains Wayland native.
Existing macOS and Windows implementations are unchanged.

## KDE Plasma 6 keyboard helper

Build the optional helper against development headers for the **exact installed
KWin version** and Qt 6. KWin's input-filter interface is private, so rebuild this
helper when KWin changes; do not distribute a locally built helper for other versions.
The standard GTK build does not require these dependencies. The helper also
provides Right Alt, Right Ctrl, and logical Hangul recording, including
hold-to-record releases.

```sh
# kwin-dev and Qt 6 development packages must match the installed desktop.
python3 native/linux/kwin-extension/build.py
./native/linux/install.sh
```

If headers are extracted rather than installed, set `GIVOICE_KWIN_INCLUDE_DIR`
to the extracted `usr/include` directory. The installer includes the helper when
built and enables its small declarative KWin bootstrap to discover user plugins
at login. Build with the same `GIVOICE_INSTALL_PREFIX` used for installation.
Log in again after the initial helper installation, or load the bootstrap in KWin.
Givoice also requests helper loading at startup. The helper observes Givoice's
D-Bus recording state, releases its cancellation state when the app exits, and
keeps a consumed Escape held through key-up without touching the recording shortcut.
The caption editing helper uses a new plugin ID (`givoice-shortcuts-v9`) so KWin
does not reuse an older library cached in the current session. Startup unloads
the earlier helper before loading this one.

Quit idle Givoice, then run `native/linux/test.sh --kde-escape` in a live KDE
session. The private test injects keys only while its test window has focus,
checks held recording-key releases, toggle/modifier cancellation and idle Escape,
and unloads its temporary driver on completion. It does not record or upload audio.
GNOME's isolated equivalent is `native/linux/test.sh --escape`.

## Local files and checks

Preferences: `${XDG_CONFIG_HOME:-~/.config}/givoice/config.toml`.
API key: `user_config.json` in the same directory (property `api_key`).
Both files are written atomically with mode `0600`. Preferences use the same TOML
keys and string arrays as macOS/Windows, with Linux-only `shortcuts_enabled`.
The bundled [tomlc17 parser](vendor/tomlc17/README.md) needs no installed TOML package.
On startup, absent TOML is automatically migrated from `config.ini`, then
`settings.ini`; old files remain unchanged for recovery and may contain old keys.
New TOML wins over both legacy files. Invalid TOML or credential JSON stops startup
with an error instead of overwriting files or falling back to old values.
`givoice --config-path` reports the active path without migrating or opening GUI.
Recordings/diagnostic log: `${XDG_DATA_HOME:-~/.local/share}/givoice/logs/`
(`recording-*.wav` and `debug.log`).
API keys are stored locally in plaintext with user-only file permissions. The app
never prints keys or transcripts to diagnostic output. Recordings are uploaded
only when a recording is finished for transcription. Cancellation stops the
request but cannot recall audio already uploaded. Remove these folders after
quitting to delete local data.

`./native/linux/test.sh` runs core, local mock-HTTP/provider-model, portal,
key-command, and original-widget rendering tests without API keys.
`./native/linux/test.sh --desktop` additionally opens a native window and records
three seconds from the real microphone, cancels without uploading, and verifies
the WAV, Korean clipboard, mute restoration, selectors, and ordered results. Run this optional check in a live desktop session.

Portal API references: [GlobalShortcuts](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.GlobalShortcuts.html),
[RemoteDesktop](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.RemoteDesktop.html),
[Clipboard](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.Clipboard.html).

`./native/linux/test.sh --paste` checks the production paste scheduler in a private
focused entry: 20 Korean clipboard pastes and Enter presses, without recording or
network requests. It stops immediately if that window loses focus.

`./native/linux/test.sh --kde-shortcuts` validates all seven Settings presets on a
live KDE Wayland session using a private focused entry, with no audio or uploads.
It covers portal/native binding, long holds, taps, real repeated-key events,
modifiers released first, consumed key events, preset changes, and native capture
pause/rebind/disable while held. Quit idle Givoice first. The private KWin driver
refuses presses outside that test window. Verified on KWin 6.6.6.

## Long-running resource checks

The Linux build bundles an app-private AT-SPI client and GTK bridge from the pinned sources in native/linux/vendor/atspi-runtime. Clients use the authenticated accessibility bus; the bridge releases disconnected direct peers. System libraries, portal services, permissions, and login startup are unchanged. Both the local installer and Debian package include the private runtime and its source/build inputs. An incomplete runtime installation is refused rather than silently loading the affected system library.

Hidden overlay animation stops. Audio-restore retries are tracked and removed on success/shutdown. Clipboard writes use nonblocking pipes, a five-second cancellation deadline and at most eight active transfers; shutdown cancels pending writes. debug.log rotates at 4MiB with one backup. The default test suite includes 10,000 restore cycles and 100 unread clipboard transfers with FD-baseline checks.

## Upload audio preparation

The shared native C pipeline uses the bundled Silero VAD neural model to remove
only non-speech runs of at least 1 second, keeping 300 ms beside speech. There
is no new setting. Detection and Opus encoding run while recording. Original recordings remain in logs; upload
copies are temporary.
All-silent recordings of at least 1 second skip HTTP; short answers pass through.
Empty text in continuous input sends nothing and keeps the next turn recording.
See [shared audio defaults, measurements and tests](../shared/audio/README.md).
`audio_prepare` debug events contain original/upload/saved bytes and processing
time for trimmed, unchanged, no-speech and fallback results.
`audio_voice` events add the numbers behind the voice split, without audio or text.

Widget placement combines normal/minimal style with the seven positions, plus
one hidden choice (15 choices). `minimal_top_left` through `minimal_bottom_right`
use a 69×30 logical-pixel pill with a red recording dot and elapsed `mm:ss`.
The dot diameter follows the strongest existing spectrum band, from 6 pixels
when quiet to 12 pixels at full level. There is no separate volume
bar; its space and excess right padding are removed. During processing the dot
becomes an 8-pixel white dot whose opacity smoothly cycles from 30% to 90%
over one second. It remains visible through pasting and microphone setup; the
continuous-input handoff does not hide the widget. Elapsed time remains visible.
Edge padding is 8 logical pixels rather than the normal widget's 40. Both styles
follow desktop scaling.
The minimal dot uses the latest FFT window without the regular 30ms power
average. Linux requests 20ms capture fragments for minimal widgets instead of
100ms; actual delivery latency depends on the audio server. Only the displayed
range expands (6–12px); the 69×30 window and quiet-dot size stay the same.
