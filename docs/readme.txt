Givoice — installed app settings guide / 설치된 앱 환경설정 안내
================================================================

This readme.txt is shipped with the app. No repository access or network
connection is needed to use the instructions below.

Installed guide locations:
- macOS: Givoice.app/Contents/Resources/readme.txt
- Windows: readme.txt beside Givoice.exe (created on first launch)
- Linux .deb: /usr/share/doc/givoice/readme.txt
- Linux local install: <install prefix>/share/doc/givoice/readme.txt

한국어 안내: 아래 OS별 실제 사용자 설정 파일을 수정하세요. 설치 폴더의 파일은
안내 문서입니다. 앱을 종료한 뒤 설정을 편집하고, 다시 실행해야 반영됩니다.

Givoice stores preferences in editable UTF-8 text files. Use this guide when a
user asks to change Givoice's language, recording behavior, shortcut, widget,
sound, recognition words, or replacement rules. There is currently no
file watcher or automatic reload after an external edit.

## 스페이스바로 연속 입력하기 (연속 음성 입력, Space)

기본 녹음 단축키는 macOS 오른쪽 Command, Windows 오른쪽 Alt, Ubuntu Ctrl+Alt+Space입니다.
단축키를 바꿨다면 현재 설정한 키를 사용하세요. 별도 연속 입력 스위치는 없습니다.

1. 입력할 곳에 커서를 놓고 녹음 단축키를 1초 안에 눌렀다 떼세요. 손을 뗀 뒤에도 녹음 위젯이 보이면 준비된 겁니다.
2. 첫 문장을 말하고 스페이스바만 한 번 누르세요. 입력이 끝나면 다음 녹음이 소리 없이 시작됩니다. 위젯이 다시 녹음 상태가 되면 다음 문장을 말하세요.
3. 계속하려면 스페이스바를 반복해서 사용하세요. 마지막 문장은 녹음 단축키를 다시 눌러 입력하고 끝냅니다. Esc는 현재 녹음을 취소합니다.

예를 들어 메모장에 두 문장을 쓰려면 자동 전송을 끄고 다음 순서로 연습하세요.

녹음 단축키 짧게 → “오늘은 여기까지입니다” → Space → 녹음 재개 확인 → “내일 다시 만나요” → 녹음 단축키

자동 전송을 켜면 문장마다 Enter도 눌립니다. 한 문서에 여러 문장을 이어 쓰려면 꺼 두세요.
스페이스바가 띄어쓰기만 하나요? 녹음 위젯이 보이는지 확인하고 모든 키에서 손을 떼세요. 글자를 입력하거나 Tab, Backspace, Delete를 누른 직후에는 1초 이상 기다렸다가 스페이스바만 누르세요.

## Locate the installed user's files

| Platform | Preferences | API key |
| --- | --- | --- |
| macOS | `~/Library/Application Support/givoice/config.toml` | `user_config.json` in the same directory, property `api_key` |
| Windows | `%APPDATA%\givoice\config.toml` | `user_config.json` in the same directory, property `api_key` |
| Linux | `${XDG_CONFIG_HOME:-~/.config}/givoice/config.toml` | `user_config.json` in the same directory, property `api_key` |

Resolve paths in the environment of the account running the installed app.
Windows packaged apps may redirect application data; if the file is absent at
the normal location, locate the existing `givoice` directory in that app's
package data before creating a second configuration. On macOS, first launch
creates the annotated preferences file if missing. Windows and Linux also create
an annotated default file on first launch, without copying environment API keys
into it. Existing files are not replaced during startup.
Bundled `config.toml.example` files are templates, not the live preferences.

## Find settings from the installed executable

Run `givoice --config-path` (Linux), `Givoice.exe --config-path` (Windows), or
`/Applications/Givoice.app/Contents/MacOS/Givoice --config-path` (macOS).
Use the actual installed executable path if it differs. This prints the active
preferences path without starting the GUI or requesting permissions. `--help`
also documents discovery. Agents should capture stdout; on Windows, redirect or
pipe stdout when invoking a GUI executable from a console.

Each saved preferences file includes comments explaining its fields, so it can
be edited without reading this guide. Comments are refreshed when the GUI saves.
Linux automatically migrates legacy `config.ini`, or `settings.ini` if no
`config.ini` exists, on normal startup when `config.toml` is absent. Preferences
move to commented TOML with the same key names as macOS/Windows. Stored API keys
move to `user_config.json`; other JSON properties are preserved. Original INI
files remain unchanged for recovery and may still contain the old API key.
`config.toml` always takes precedence after migration. `--config-path` reports
legacy paths before migration and TOML afterward, without performing migration.
An invalid TOML or credentials JSON stops Linux startup rather than replacing
files or silently loading old values. Fix the indicated syntax or value and retry.

## Change and apply

1. Identify the OS and the existing preferences file. Read only the values needed
   for the request. Legacy Linux INI files contain the API key; do not dump
   credentials files or legacy INI contents into tool output or a response.
2. Have Givoice idle and quit it before editing to avoid an in-memory settings
   save overwriting the edit. Do not interrupt an active recording or transcription.
3. Back up the existing file privately, then change only the requested keys.
   Preserve unrelated values, comments, and API credentials. Add a missing key
   once; avoid duplicate keys. Keep credentials and Linux backups private
   (mode `0600` on Unix). Prefer replacing the file atomically.
4. Validate types, supported values, and syntax. Invalid settings may silently
   fall back to defaults on macOS/Windows; Linux reports an error. Use the
   common syntax below even if a general TOML
   library supports more features.
5. Relaunch the installed app. If editing while it is running was unavoidable,
   use the menu's Restart action before any Settings save. Opening Settings and
   clicking Save does **not** reload externally edited preferences.
6. Confirm the file contains the requested values and, when possible, check the
   relaunched Settings window. Report what changed and whether the app was
   relaunched; do not claim runtime verification from a file check alone.

GUI saves rewrite the preferences file. Generated comments describe each field,
but arbitrary user comments are currently not preserved by GUI saves.

## Preference names and values

Defaults below are the code defaults. An existing file or the macOS bundled
template can supply different values; keep those unless the user requests a change.

| Meaning | Key | Values / default |
| --- | --- | --- |
| Transcription engine | `transcription_engine` | macOS/Windows only: `openai`, `elevenlabs`, `groq`; absent / `auto` preserves legacy API-key-prefix selection |
| Transcription language (also UI language where supported) | `language` | String, e.g. `"ko"`, `"en"`, `"ja"`; default `ko` |
| Recording time limit | `recording_time_limit_minutes` | Integer: `10`, `20`, `30`, `60`; default `30` |
| Log and recording retention | `log_retention_hours` | Integer hours: `1`, `24`, `168`, `720`; default `168` |
| Press Enter after pasting | `auto_send` | Boolean; default `true` |
| Mute system output while recording | `mute_during_recording` | Boolean; default `true` |
| Start, stop and Space cue volume | `recording_start_sound_volume` | Integer percent, `0`–`200`; `0` disables it; default `100`; Linux sound follows system output mute |
| Recording widget placement | `overlay_position` | `hidden`, or `top_left`, `top_center`, `top_right`, `center`, `bottom_left`, `bottom_center`, `bottom_right`; prefix any of the seven positions with `minimal_` for a compact time/volume widget near the edge; default `bottom_center` |
| Remove filler words | `no_verbatim` | Boolean; default `true`; sent only to ElevenLabs `scribe_v3` / `scribe_v2` / `scribe_v2_medical` |
| OpenAI model | `openai_model` | String; code default `gpt-transcribe` on macOS/Windows, `gpt-4o-mini-transcribe` on Linux |
| ElevenLabs model | `elevenlabs_model` | String; default `scribe_v3` |
| Groq model | `groq_model` | String; default `whisper-large-v3-turbo` |
| Recognition words | `keyterms` | Array of individual strings, at most 100; default `[]`; commas within a word are literal |
| Replacement rules | `replacements` | Ordered array of individual rule strings; default `[]` |
| Recording trigger | `shortcut` | Platform-specific, see below. A tap records until the next press; holding over one second stops on release |
| Recording triggers | `shortcuts` | String array on every OS. A nonempty array overrides `shortcut`; `[]` keeps the legacy single trigger. Every selected key has the same tap/hold behavior |
| Linux shortcut authorization state | `shortcuts_enabled` | Linux only; app-managed boolean, default `false`; do not edit to bypass portal authorization |

Realtime models: OpenAI `gpt-live-transcribe`, ElevenLabs `scribe_v3_live` or `scribe_v2_realtime`. In direct mode macOS and Windows type the words into the focused field while you speak and revise them in place; Linux shows them in the recording widget and types once at the end. There is no delay after recording; Esc during recording cancels. A failed connection sends the recording to a regular model instead.

Start at login is not a preferences key. The Settings checkbox (로그인 시 자동 실행)
reads and writes the OS registration itself, and an enabled registration is
refreshed to the running executable at each launch. Default: off. Enable it only
when the user asks:

- Linux: `~/.config/autostart/com.videostew.givoice.desktop`
- macOS: `~/Library/LaunchAgents/com.videostew.givoice.login.plist`
- Windows: value `Givoice` under `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`

In Settings, keys longer than 20 characters show the first and last 10 characters.
Each hidden character is shown as one asterisk. Shorter keys and 20-character
keys are fully masked. Clicking or selecting a saved key never reveals the original.
Type or paste a complete replacement. Only the new key stays visible until save
or cancel. Leaving the field untouched preserves the saved key. After saving,
reopening Settings shows the masked key. Cancel discards unsaved changes.
On Linux you can save a different key or model while dictating. The current
recording keeps its original key and model. The next recording uses the new ones.

On macOS/Windows, choose the engine at the top of Settings. API engines show one
key field and one Create Key button for the selected service. Each service's key
and model are retained when switching engines. `user_config.json` keeps the active
`api_key` and an `api_keys` object keyed by `openai`, `elevenlabs`, and `groq`.
Never put credentials in config.toml.
Older macOS/Windows configs (`auto` or no engine) and Linux select the provider
from the API-key prefix (`sk-`, `sk_`, `gsk_`), not from the model name.
Changing a model alone does not switch providers. Leave credentials
alone unless the user requests an API-key/provider change. Never print the key.
When no stored key is present, legacy auto mode and Linux check `ELEVENLABS_API_KEY`,
`GROQ_API_KEY`, then `OPENAI_API_KEY`. Explicit API engines on macOS/Windows check
only the corresponding provider's environment variable. A desktop launch may have a
different environment from the agent's shell.

Legacy `system` settings switch to the API provider matching a saved key (or an
environment key), defaulting to OpenAI when no key is available. The system engine
is no longer offered in Settings. Saved service keys and models are retained.

### Widget style and placement

The placement picker has 15 choices: hidden, seven regular positions, and seven
minimal positions. Minimal positions use the `minimal_` prefix, such as
`minimal_bottom_center`. The minimal widget is 69 x 30 logical pixels: a red
recording dot and elapsed mm:ss, without a separate volume bar. The dot diameter
responds to the strongest existing spectrum band, from 6 pixels when quiet up
to 12 pixels at full level. During transcription the dot becomes
an 8-pixel white dot whose opacity smoothly cycles between 30% and 90% over
one second. It stays visible during transcription, pasting and microphone setup;
the last elapsed time stays visible until the next recording starts.
The dot uses the latest FFT window without the regular 30ms power average.
The removed bar's space and excess right padding are removed. Edge padding is
8 logical pixels instead of 40; desktop scaling applies. The regular style is
260 x 52.

### Shortcuts

Continuous dictation with Space

1. Place the cursor in a text field. Tap the recording shortcut and release it in under a second. The widget should still show that recording is active.
2. Say a sentence and press Space alone. After the text appears, recording restarts silently. Wait for the widget to show recording again before speaking.
3. Repeat with Space to keep going. After the last sentence, press the recording shortcut again to insert it and stop. Esc cancels the current recording.

Auto Send presses Enter after each insertion. Turn it off to build a draft in one field.
Space only inserts a space? Keep the recording widget visible and release all keys. After typing or pressing Tab, Backspace or Delete, wait at least one second before pressing Space alone.

For agents answering “How do I keep recording?” or “Why does Space only type a space?”:
- Check the installed user's `shortcuts` first, falling back to `shortcut` if empty.
  Defaults are Right Command on macOS, Right Alt on Windows and Ctrl+Alt+Space
  on Ubuntu. Release Ctrl and Alt before using Space to finish a sentence.
- A hold of one second or longer stops on release. Use a short tap instead.
  There is no continuous-mode switch. Leave `overlay_position` visible.
  Both regular and minimal widgets work. `hidden` disables Space capture.
- Each typed space restarts the one-second typing interval. Modified Space
  and Enter keep their normal behavior. On macOS, Space itself cannot serve
  as both the recording trigger and the continuation key. On Linux, Space
  relies on the GNOME Shell or KWin integration used for global Escape.
- `auto_send` controls Enter only. Empty results skip input and Enter, then
  recording resumes. A transcription or input failure stops continuation.
- For a usage question, explain the current shortcut and steps before editing
  anything. No API key, recording or transcript is needed to explain the controls.

The start cue rises and the stop cue falls. Space plays a single tone at the same volume.
Output muting waits until the cue ends, even if the next recording starts earlier.

- macOS: `right_command` (default), `left_cmd`, `right_option`, `left_option`,
  `right_ctrl`, `left_ctrl`, `right_shift`, `left_shift`.
- Windows: `right_alt`, `left_alt`, `right_ctrl`, `left_ctrl`, `right_shift`,
  `left_shift`. The default `right_option` is an alias for `right_alt`.
- Linux (GNOME and KDE Plasma): requires xdg-desktop-portal and the matching
  xdg-desktop-portal-gnome / xdg-desktop-portal-kde backend. Keep both installed
  when switching desktops; log in again after installing a missing backend.
  Shortcut and keyboard permissions are granted separately by each desktop;
  their keyboard permission restore tokens are stored separately.
  Global Escape cancellation uses the bundled GNOME Shell extension or the
  optional KWin 6 helper built against the installed KWin version; KDE helper
  installation is described in linux-readme.md beside this guide.
  Portal accelerator string, default `CTRL+ALT+space`. A changed shortcut
  may require desktop portal approval; use the app's shortcut registration flow
  if needed. A file edit cannot grant keyboard/paste permissions.

### Shared TOML syntax

Use top-level `key = value` assignments, double-quoted strings, lowercase
`true`/`false`, integer numbers, and arrays kept on a single line. macOS uses a
limited parser: avoid TOML sections, single-quoted strings, and multiline arrays.
Use JSON-compatible escaping inside strings. `#` comments are supported.

For “turn off automatic sending and the sound, and hide the widget,” edit:

```toml
auto_send = false
recording_start_sound_volume = 0
overlay_position = "hidden"
```

For recognition words and replacement rules:

```toml
keyterms = ["Givoice", "VideoStew"]
replacements = ["기보이스 => Givoice", "비디오 스튜 => VideoStew"]
```

### Linux migration field mapping

Do not edit legacy INI after TOML has been created; it is a recovery copy.
The migration maps:

| Legacy INI field | TOML field |
| --- | --- |
| `hold` | dropped; recording mode now follows how long the shortcut is held |
| `sound_volume` | `recording_start_sound_volume` |
| `limit_minutes` | `recording_time_limit_minutes` |
| `retention_hours` | `log_retention_hours` |
| comma/newline `keyterms` | array of individual `keyterms` strings |
| newline `replacements` | ordered array of individual `replacements` strings |
| `api_key` | JSON property `api_key` in `user_config.json` |

All other existing preference fields keep their names. Linux's internal shortcut
authorization state stays in the Linux-only `shortcuts_enabled` field.
Linux supports standard TOML via a bundled parser, including multiline arrays and
literal strings. For shared edits across OSes use the restricted syntax above,
since macOS currently has a smaller parser. Array items must be individual
single-line words/rules; use separate entries instead of embedded line breaks.

Recognition words are provider hints. The two local replacement types have
separate left and right fields in Settings. In TOML, a whole-utterance command
uses `==>`, e.g. `replacements = ["클리어, clear ==> /clear"]`. Only commands
split the left field on commas. The best matching command returns its output
before ordinary replacements. Matching ignores case, surrounding whitespace and
common sentence punctuation. By default "Clear?" matches, "clear all" does not. No command
is installed by default.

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

Ordinary replacement rules run in order and accept `=>` or `->`; an empty right side
deletes matching text. On all three platforms, recognized bracket tokens such as
`[enter]` and `[cmd+k]` can execute keystrokes. Add those only when the user asks
for that behavior. On Linux, `cmd` maps to Ctrl.

For older installed releases, inspect the existing settings before assuming
every key is available. This guide ships with the app version it describes.

Linux KDE Plasma 6: Alt_R and Control_R require the bundled Givoice KWin helper
installed and loaded. Hangul also uses that helper when available. Combination
presets use KDE GlobalShortcuts, update the app's saved binding when changed,
and verify the actual assignment. Conflicts are reported instead of claiming success.

## Automatic upload audio preparation

All three platforms use the same bundled Silero VAD v6.3 neural speech
detector, built into the app (no download or extra runtime). Speech preservation
takes priority over maximum reduction: the detection threshold is 0.3, below the
model's usual 0.5, so quiet word onsets stay. Non-speech runs lasting at least
1 second, including steady background noise, are shortened in the upload copy,
retaining 300 ms at each speech boundary. Short pauses and recordings
shorter than 1 second stay intact. Longer recordings with no detected speech
skip transcription. Originals are kept in the normal recording logs. This does
not denoise speech or remove background noise overlapping speech; sung lyrics
count as speech, and mumbling barely louder than the background may be cut.
No additional setting is needed. Unsupported WAVs and preprocessing failures use the original.
Detection and Opus encoding run while recording, so stopping does not wait for them.
Debug logs record original/upload/saved bytes, preparation time and the outcome
for every prepared recording, including unchanged ones. Upload size is a prepared
file size, not measured network traffic.

Bundled Silero VAD model (https://github.com/snakers4/silero-vad) license:

MIT License

Copyright (c) 2020-present Silero Team

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
