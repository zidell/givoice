# Shared upload audio preparation

Linux, macOS and Windows compile the same C implementation. This is an upload
optimization, with no preference or microphone gain change. Originals remain
in the recording log directory. It does not denoise speech or remove noise
overlapping speech.

- Input: 16 kHz, mono, signed PCM16 RIFF WAV; regular and extensible PCM fmt are supported.
- Detect speech in 20 ms frames with WebRTC VAD through libfvad, mode 0 (quality,
  the least aggressive mode). The upstream API notes that stronger modes increase
  missed speech, so speech preservation takes precedence over maximum savings.
- Remove only non-speech runs of at least 2 seconds, including leading/trailing
  waits. Preserve 300 ms beside each speech boundary and keep short pauses intact.
- Recordings shorter than 2 seconds pass through unchanged, protecting short
  and quiet answers. Longer recordings with no detected speech skip transcription.
- These are conservative project defaults, not a universal dB standard. Low-level
  white noise can leave a short false positive at startup; VAD is not perfect.
- Unsupported files or preprocessing/write errors use the original audio.
  Prepared files are temporary, and cancellation/completion removes them.
- Continuous input remains active when the final text is empty, whitespace-only,
  removed by replacement rules, or a recording is too short. It sends no text or
  Enter and starts the next turn silently. Esc and real transcription/input errors
  still stop the action. Ordinary stopped recordings do not restart automatically.

## Measurements and adjustment history

2026-11-27 initial defaults: mode 0, 2-second runs, 300 ms padding. Shared tests
preserved every sample of the bundled 5.4-second speech fixture, including at
0.1 gain. Adding 300 seconds of silence produced 9,772,844 input bytes and
191,404 output bytes (98.0% reduction), taking about 80–90 ms on the local Linux
machine. Low white noise, short pauses, 200 ms speech, metadata/extended fmt,
partial frames and invalid WAVs are tested too.

The first read-only measurement of the 20 latest local recordings excluded one
unfinished recording. The remaining 19 contained 19,978,436 bytes; output remained
19,978,436 bytes (0% reduction), with 149.4 ms total VAD processing (7.9 ms mean).
No 2-second non-speech runs were detected under these defaults. This is measured
behavior, not evidence that every frame actually contained speech. A real long
waiting period is still needed to judge practical savings. No personal recordings
or transcripts are included in this repository or uploaded for this measurement.

Each readable preparation logs one `audio_prepare` event with `outcome`
(`trimmed`, `unchanged`, `no_speech`, `fallback`), `original_bytes`, `upload_bytes`,
`saved_bytes`, and `processing_ms`. `upload_bytes` is the prepared WAV payload,
not measured network traffic or a confirmation of successful upload. Use the
existing transcription HTTP completion logs to distinguish completed requests.
The combined byte fields include unchanged recordings in the savings denominator.

## Dependency and checks

`vendor/libfvad` is an unmodified C/header subset of
https://github.com/dpirch/libfvad at commit
`532ab666c20d3cfda38bca63abbb0f152706c369`. LICENSE, PATENTS and AUTHORS are retained.
The test fixture `tests/data/speech16.wav` is upstream
`tests/data/audio_tiny16.wav` from that same revision. No runtime model download,
Python, FFmpeg executable or separately installed VAD library is needed.

Linux: `bash native/linux/test.sh` runs the common real-audio tests plus local HTTP
tests that verify a trimmed upload and no HTTP request for an all-silent recording.
`bash native/linux/test.sh --turn` checks continuous-input delivery/restart using
fake microphone, transcription, keys, clipboard, cues and output muting.
SwiftPM builds the local GivoiceAudio C package; Cargo uses `cc` to compile it.
