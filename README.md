# Givoice

[![CI](https://github.com/zidell/givoice/actions/workflows/ci.yml/badge.svg)](https://github.com/zidell/givoice/actions/workflows/ci.yml) [![License: PolyForm Perimeter](https://img.shields.io/badge/License-PolyForm%20Perimeter-blue.svg)](LICENSE)

[English](README.md) | [한국어](README.ko.md) | [中文](README.zh-CN.md) | [日本語](README.ja.md) | [Español](README.es.md)

[![Givoice transcribes a spoken reply and pastes it into a chat](assets/demo.gif)](https://zidell.github.io/givoice/?lang=en)

> Givoice is a personal project released for free. You are welcome to use it, but feature requests, bug reports, and support requests are not accepted. If you need something different, fork it and adapt it. You may not distribute it as a competing product.

Givoice is a voice-input app that transcribes microphone recordings and pastes the resulting text into the active input field. It deliberately keeps the feature set small and is implemented natively, with an idle-memory target of roughly 20 MB. Use an OpenAI, ElevenLabs, or Groq API key (Groq can be used for free). It does not bundle a model.

## Features

- One key does both: tap it to keep recording until you press it again, or hold it for more than a second and recording stops when you let go. Escape cancels, and recordings have a time limit.
- During toggle recording with the widget visible, press Space to play a single tone and transcribe/paste the current turn. On Linux the microphone stays open for 100 ms after a stop or Space, then closes before the cue. The next recording starts automatically without another sound. The automatic Enter setting controls whether it also sends. Within one second of typing a character, Tab, Backspace or Delete, Space goes to the editor and restarts the one-second interval. Enter and modified Space keep their normal behavior.
- Trims long non-speech waits from upload copies automatically while preserving speech margins and the original recordings. Empty continuous-input results skip input and keep the next turn recording.
- Shows recording and transcription status plus live input level in a small widget, placed at the bottom center of the screen by default, or hidden entirely.
- Even with the widget hidden, the menu bar (tray) icon turns red while recording and orange while transcribing.
- Lets you change the shortcut, language, model, sound-effect volume, recording-widget position, and automatic Enter key in Settings.
- Widget placement offers seven regular and seven minimal positions. Minimal widgets show only a dot and elapsed time, with a smaller pill close to the screen edge.
- **Recognition words** improve accuracy for proper nouns, and **replacement words** (`find => replace`) fix stubborn mishearings right before pasting. **Command replacements** match a whole utterance, so `클리어, clear` can insert `/clear` for “Clear?” while leaving “clear all” alone. Write `[enter]` or `[cmd+k]` in the replacement to press that key right there.
- Original recordings (WAV) are kept so a network or API failure never loses what you said. Choose how long logs and recordings are kept in Settings (1 hour, 1 day, 7 days, or 30 days; 7 days by default); older ones are deleted automatically. **Logs & Recordings Folder** in the menu opens them together with the diagnostic log. API keys and transcribed content are never written to the logs.
- If focus moved and the result was lost or landed in the wrong place, choose **Paste Again** at the top of the menu to paste the last result where your cursor is now. The result stays in memory only until the app quits, and the automatic Enter is not repeated.

## Why I made it

There are already many voice-input apps. After trying a number of paid and free options and reading user experiences on Reddit, I found that local STT models still fell short on accuracy. For everyday use, OpenAI and ElevenLabs STT APIs seemed the most accurate and reliable choices. Paid apps often cost too much for what they offered, required frequent bug-fix updates because of feature bloat, or used more than 100 MB of memory while idle. Some free apps did not meet expectations for polish or distribution quality.

## Preview

The images below show the app's control menu and usage flow.

### Control menu

| macOS | Windows |
| --- | --- |
| ![Givoice menu open from the macOS menu bar](assets/screenshots/macos-menu-preview.png) | ![Givoice menu open from the Windows tray](assets/screenshots/windows-menu-preview.png) |

### Usage flow

| macOS | Windows |
| --- | --- |
| ![Givoice recording, transcribing, and automatically pasting on macOS](assets/screenshots/givoice-flow.gif) | ![Givoice recording, transcribing, and automatically pasting on Windows](assets/screenshots/givoice-windows-flow.gif) |

## Install

See the [Givoice download page](https://zidell.github.io/givoice) for downloads and installation instructions. Every file is published on [GitHub Releases](https://github.com/zidell/givoice/releases) under a fixed name, and the download page links to the newest one directly. Release builds download updates in the background and use them on the next launch. Older Windows and Ubuntu installations need a one-time manual upgrade to get this behavior.

| Operating system | File | Install or run |
| --- | --- | --- |
| macOS Apple Silicon | `Givoice-macos-arm64.dmg` | Open the DMG and copy the app to Applications |
| macOS Intel | `Givoice-macos-x64.dmg` | Open the DMG and copy the app to Applications |
| Windows 10/11 x64 | `Givoice-windows-x64.exe` | Run the EXE; no installation needed |
| Ubuntu 24.04+ amd64 | `Givoice-ubuntu-amd64.deb` | [Native Linux installation](native/linux/README.md) |

### Ubuntu (native Linux app)

Ubuntu support is available as a compiled GTK desktop app alongside the macOS
and Windows apps. Download the `.deb` from
[the latest Ubuntu release](https://github.com/zidell/givoice/releases?q=linux-v&expanded=true)
or see [Ubuntu build, installation, and usage](native/linux/README.md).
It supports PipeWire/PulseAudio recording, the three STT providers, and portal-based
global shortcuts and automatic paste on supported GNOME and KDE Plasma desktops.

## First use

1. Open **Settings...** from the Givoice menu-bar or tray icon and choose **OpenAI**, **ElevenLabs**, or **Groq**. The key field has one **Create Key ↗** button for the selected service. Groq's default model is `whisper-large-v3-turbo`.
2. On macOS, allow Microphone and **System Settings → Privacy & Security → Accessibility** permissions. On Windows, allow desktop-app microphone access under **Settings → Privacy & security → Microphone**. On Ubuntu, register the global shortcut and allow keyboard control (automatic paste) in the Shortcuts / Permissions tab when the system dialog asks.
3. Put the cursor in the field where you want text, then hold Right Command (macOS), Right Alt (Windows), or Ctrl+Alt+Space (Ubuntu) while speaking. Release the key to paste the transcription. With a realtime model (`gpt-live-transcribe`, `scribe_v3_live` or `scribe_v2_realtime`), macOS and Windows default to live cursor input where supported. You can also select a bubble for unsupported apps or always use the bubble. Ubuntu always shows the preview in the widget. Bubble mode inserts the result once at the end. See [command similarity and input modes](docs/agent-settings.md#recognition-and-replacement).

In Settings you can change the shortcut, recording time limit (10, 20, 30, or 60 minutes; 30 by default), recognition language, cue volume for start, stop and Space, and automatic sending. With automatic sending enabled, Givoice presses Enter after pasting. To automatically type into a Windows app running as administrator, Givoice may also need to run as administrator.

### Continuous dictation with Space

1. Place the cursor in a text field. Tap the recording shortcut and release it in under a second. The widget should still show that recording is active.
2. Say a sentence and press Space alone. After the text appears, recording restarts silently. Wait for the widget to show recording again before speaking.
3. Repeat with Space to keep going. After the last sentence, press the recording shortcut again to insert it and stop. Esc cancels the current recording.

Auto Send presses Enter after each insertion. Turn it off to build a draft in one field.

Space only inserts a space? Keep the recording widget visible and release all keys. After typing or pressing Tab, Backspace or Delete, wait at least one second before pressing Space alone.

> Ask your agent, “Check Givoice’s readme.txt and my current shortcuts. Walk me through continuous dictation with Space without changing my settings.”

## Configure with an AI agent

Givoice stores preferences in editable text files on macOS, Windows, and Linux.
The installed app includes an offline `readme.txt` ([contents](docs/readme.txt))
with file locations, supported values, platform differences, and how to apply edits.
Use `--help` to discover `--config-path`, which prints the active preferences path.
Preferences include comments describing individual fields and supported values. External edits require an
app restart; saving in the Settings window does not reload them.

See [Agent Configuration Accessibility](https://github.com/zidell/agent-configuration-accessibility)
for reusable design conventions, format tradeoffs, examples, and blind-agent test results.

## STT providers

On macOS/Windows, choose the engine at the top of Settings; each API service retains its own key and model. Linux and older configurations select the provider from the API-key prefix.

| Provider | API key prefix | Default model |
| --- | --- | --- |
| OpenAI | `sk-` | `gpt-transcribe` |
| ElevenLabs | `sk_` | `scribe_v3` |
| Groq | `gsk_` | `whisper-large-v3-turbo` |

Groq uses an OpenAI-compatible transcription API. Select Groq and use **Create Key ↗** in Settings; after entering the key, you can load the model list.

### Getting an API key

Paste a key created with the steps below into **Settings... → API Key** in Givoice, then click **Refresh**. Treat a key like a password: never share it or post it publicly.

The route to key creation differs by service. Notably, a ChatGPT subscription is separate from OpenAI API billing, and ElevenLabs requires a Full Seat to create a personal API key. Groq has the lowest barrier to trying it for free, but its free tier has usage and rate limits.

#### OpenAI

1. Sign in or create an account on the [OpenAI API keys page](https://platform.openai.com/api-keys).
2. Set up an API payment method or credits under **Billing** in the API Platform. A ChatGPT Plus or Pro subscription alone does not include API usage.
3. Select the project to use. Individual users can keep the default project.
4. Click **Create new secret key**, name it, and create the key.
5. Copy the displayed `sk-…` key into Givoice.

OpenAI API keys are created per project; permissions and usage limits can be managed in project settings. [Official OpenAI guide](https://help.openai.com/en/articles/9186755)

#### ElevenLabs

1. Sign in or create an account on the [ElevenLabs API keys page](https://elevenlabs.io/app/developers/api-keys).
2. Confirm that you have the **Full Seat** required to create a personal API key. Otherwise, the appropriate plan or workspace-admin setting is needed.
3. Create a key in the personal API-key list and give it a recognizable name.
4. Copy the resulting `sk_…` key into Givoice.

Personal keys can be created and rotated in personal API-key settings. [Official ElevenLabs guide](https://elevenlabs.io/docs/overview/administration/workspaces/api-keys)

#### Groq

1. Sign in or create an account on the [Groq Console API keys page](https://console.groq.com/keys). Keys can be created on the free tier.
2. If this is your first time, create a project or select the default project from the project selector.
3. Click **Create API Key**, name it, and create the key.
4. Copy the resulting `gsk_…` key into Givoice.

Groq keys belong to the selected project, and the free tier has request and audio-processing limits. A payment method is required to move to the paid Developer tier for higher limits. [Official Groq project guide](https://console.groq.com/docs/projects), [billing guide](https://console.groq.com/docs/billing-faqs)

## Troubleshooting

You can check app status and errors in the menu-bar or tray menu. **Logs & Recordings Folder** in that menu opens the folder holding the diagnostic log (`debug.log`) and the original recordings (`recording-*.wav`).

- macOS: `~/Library/Application Support/givoice/logs/`
- Windows: `%APPDATA%\givoice\logs\`
- Ubuntu: `~/.local/share/givoice/logs/` (or `$XDG_DATA_HOME/givoice/logs/`)
- Development runs: `dist-native/logs/`

The [privacy notice](docs/privacy.md) explains how audio is sent and API keys are stored.

The source code is available under the [PolyForm Perimeter License 1.0.0](LICENSE): you may use and change it, but not distribute a competing product, even for free. The KWin and GNOME Shell extensions are under the [GPL](LICENSE.GPL-3.0). Versions published before this change remain under the GPLv3.
