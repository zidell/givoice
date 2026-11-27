# Changing Givoice settings with an agent

The complete, offline settings guide is [readme.txt](readme.txt). The same file is
included in installed apps:

- macOS: `Givoice.app/Contents/Resources/readme.txt`
- Windows: `readme.txt` beside `Givoice.exe` (created on first launch)
- Linux .deb: `/usr/share/doc/givoice/readme.txt`
- Linux local install: `<install prefix>/share/doc/givoice/readme.txt`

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
