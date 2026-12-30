# Changing Givoice settings with an agent

The [Android prototype](../native/android/README.md) uses its own settings
activity and Android Keystore. Do not copy desktop credentials or TOML files
to a device. Refresh models in the app and save the selected service, model
and key together. The app stores the model per provider. Auto Enter and cue
volume apply immediately. The paper plane always appears during recording and requests a send for
that segment even with Auto Enter off. The center button follows Auto Enter.
The floating microphone defaults to the center above the keyboard. Existing left or right selections are preserved.
Tapping the floating microphone returns to the same field in standby. Tap the center button to record.
Closing the typing keyboard never starts recording.
Recording cues use Android media volume and an app slider from
0 to 100% (default 80%). The rest of this document covers the three desktop apps.

The complete, offline settings guide is [readme.txt](readme.txt). The same file is
included in installed apps:

- macOS: `Givoice.app/Contents/Resources/readme.txt`
- Windows: `readme.txt` beside `Givoice.exe` (created on first launch)
- Linux .deb: `/usr/share/doc/givoice/readme.txt`
- Linux local install: `<install prefix>/share/doc/givoice/readme.txt`

## Desktop continuous dictation with Space (연속 입력)

For a usage question, follow [the installed guide](readme.txt) and the
[continuous dictation guide](https://zidell.github.io/givoice/?lang=ko#continuous).
Use the actual trigger in `shortcuts` or `shortcut`. Tap and release it in under
one second, speak, press Space alone, then wait for recording to resume before
speaking again. Press the trigger to finish the last sentence or Esc to discard it.
There is no separate continuous-mode toggle. `auto_send` controls Enter only.

If Space inserts a literal space, check for a held trigger or modifier, a hidden
widget (`overlay_position = "hidden"`), or typing within the last second.
On macOS check whether Space itself is the trigger. On Linux check GNOME Shell
or KWin shortcut integration. Give instructions without changing preferences
unless the user asks. No credentials or recordings are needed.

## Recognition and replacement

On all platforms, recognition hints (선호 단어) go to the provider. Both kinds of
replacement run locally. Desktop TOML stores them in `replacements`, for example
`replacements = ["지보이스 => Givoice", "클리어, clear ==> /clear"]`.
Use `=>` for ordered case-sensitive substring replacement. Use `==>` for
whole-utterance commands with comma-separated aliases on the left. The best
command matching the original transcript wins before any substring replacements.
Ignore case, surrounding whitespace and common sentence punctuation for this
comparison only. There are no built-in commands. The UI has separate fields for
the spoken expression and the output, so users do not type arrows.

Set command_similarity to an integer from 1 to 100 (default 100, exact).
Only final whole utterances are compared. Below 100, the highest qualifying
score wins, with ties resolved in registration order. The score is 100 times
one minus the Levenshtein distance divided by the longer length, after Hangul
syllables are split into jamo. For example 취쇼 matches 취소 at 75%, not 76%.
Above 128 Unicode scalars on either side only exact matches qualify. Lower
thresholds may trigger unwanted keystrokes, especially with auto_send.

On macOS, Windows and Android, live_input is enabled only for OpenAI and
ElevenLabs realtime models. The saved choice persists across model changes.
- bubble always shows a preview and inserts the final result once.
- auto uses the bubble when direct input is unavailable.
- direct (default) types live only where supported. Else it delivers the
  final result without a preview.
Known terminal windows on desktop and raw editors on Android skip live typing.
Windows and Android also detect some rejected input. Apps may silently
ignore input. Select bubble for those apps. Keep the desktop widget visible
to see previews. Linux shows the fixed bubble choice and ignores live_input.

Android, macOS and Windows use the Linux minimal design for bubble input.
Desktop bubbles include the volume-reactive dot and clock. Android shows
only the transcript in a temporary overlay above the fixed-height keyboard.
The recording button retains the clock and meter. Provisional words
are underlined. The capsule grows around its anchor, then scrolls to the
left. Android centers it above the keyboard. Desktop positions still use
the selected anchor and respect hidden. Direct input keeps the configured
recording widget style.

All three OSes support `shortcuts`, a TOML string array for simultaneous recording
triggers. A nonempty array overrides the legacy `shortcut`; missing or empty arrays
retain the existing single trigger. Examples: macOS
`shortcuts = ["right_command", "right_option", "f8"]`, Windows
`shortcuts = ["right_alt", "f8"]`, Linux `shortcuts = ["Alt_R", "F8"]`.
Settings offers multiple selection without replacing the original trigger.
The key that begins a held press owns its matching release; another trigger's
release cannot end it. F8 and F9 are available on all three OSes (lowercase names
on macOS/Windows). Deskflow must deliver a key event before Givoice can recognize
it; configuring multiple keys does not repair a missing event in Deskflow itself.

It describes actual per-user settings locations, platform-specific keys, supported
values, examples, and the quit/edit/relaunch procedure. Repository access is not
required. Keep `readme.txt` consistent with all three platform settings loaders.

`overlay_position` accepts `hidden`, seven regular positions, and the same seven
positions prefixed with `minimal_` (for example `minimal_bottom_center`). The
Settings placement list combines widget style and position; there is no separate
style preference. Minimal widgets show a volume-reactive red recording dot and elapsed time
in a 69×30 logical-pixel pill. The dot diameter varies from 6 to 12 pixels;
there is no separate volume bar.
While transcribing, pasting or preparing the next turn, an 8-pixel white dot
smoothly pulses between 30% and 90% opacity without disappearing.

macOS/Windows support `transcription_engine = "openai" | "elevenlabs" | "groq"`;
legacy `auto` keeps API-key-prefix selection. Linux continues to select by API
key. Each provider's credentials and model are retained when switching engines.
Legacy `system` settings switch to the provider matching a saved API key (or an
environment key); without a key, OpenAI is selected. The system engine is no longer
offered in Settings.

All platforms discover recorded Scribe models from the public ElevenLabs
`/openapi.json` upload schema without sending the API key. The picker keeps
known models offline. The list does not verify account access. Transcription
uses the key for the upload or realtime WebSocket connection.

Choose `openai_model = "gpt-live-transcribe"`, or set `elevenlabs_model` to
`scribe_v3_live` or `scribe_v2_realtime`, to stream audio while recording. The
active service must match the model; Groq only transcribes files. These choices
are built into the picker, and account access can vary (ElevenLabs asks for
extra terms for `scribe_v2_realtime`). In direct mode on macOS,
Windows and Android the words are typed into the focused field while you speak
and revised in place (underlined on Android while unconfirmed). If you press
send or edit the field yourself, what is there is left alone and only the later
words are typed. Linux shows the words inside the recording widget and types the
result once; a hidden widget shows no live text there. The finished result is
delivered at once, with no delay. Esc or cancel during recording removes what
was typed. ElevenLabs realtime models honor `no_verbatim`. If the realtime
connection fails, the same recording is sent with `gpt-4o-mini-transcribe` or
`scribe_v3`.

All platforms default to `elevenlabs_model = "scribe_v3"` for recorded audio.
Existing preferences keep their saved model. To upgrade an existing installation,
change that field to `scribe_v3` and relaunch. The `no_verbatim` option applies
to Scribe v3, v2 and v2 Medical.

The API key field never reveals a saved key on focus or selection. It shows
only the first and last 10 characters when the length exceeds 20. An untouched
field preserves the saved credential. Only a new replacement stays visible
until save or cancel, including across focus changes. Never log either value.

Linux accepts key and model changes during recording, transcription and paste.
The active recording keeps the transcription settings from its start. Saved
changes apply to the next recording, including the next continuous turn.
