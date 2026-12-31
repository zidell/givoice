# Shared upload audio preparation

Linux, macOS and Windows compile the same C implementation. This is an upload
optimization, with no preference or microphone gain change. Uploads use 16 kbps
VBR Opus (voice mode), mono, in WebM; encoding is bundled and needs no FFmpeg or
external installation. Originals remain
in the recording log directory. It does not denoise speech or remove noise
overlapping speech.

- Input: 16 kHz, mono, signed PCM16 RIFF WAV; regular and extensible PCM fmt are supported.
- Detect speech with the bundled Silero VAD v6.3 model (`silero_vad.c`,
  weights in `vendor/silero_vad`): one probability per 512-sample (32 ms)
  chunk, carrying the model's LSTM state through the recording. A 20 ms frame
  is speech when any chunk it overlaps reaches 0.3. Upstream's default is 0.5;
  the lower threshold keeps quiet word onsets. Digital-zero frames remain
  non-speech. No background-noise gate is applied on top.
- Split detected speech into exactly two loudness groups and keep the louder
  one, the main speaker. Levels are 3-second means over speech frames only. The
  split applies only when the group means differ by at least 1.5 dB and five
  pooled standard deviations, with 1 second or more of speech in each group, and
  the quieter group lies nearer the recording's non-speech background than the
  main speaker. In a quiet room a softer voice is the user trailing off;
  otherwise all speech is kept. Only loudness is judged: a similar or louder
  background voice, overlapping voices, quiet speech inside a gap under
  1 second, and recordings with only nearby voices are still uploaded. The
  speaker's own mumbling can be dropped when it sinks toward the background.
- Remove only non-speech runs of at least 1 second, including leading/trailing
  waits. Preserve 300 ms beside each speech boundary and keep short pauses intact.
- Recordings shorter than 1 second pass through unchanged, protecting short
  and quiet answers. Longer recordings with no detected speech skip transcription.
- These are conservative project defaults, not a universal dB standard. They
  prioritize preserving speech over trimming every noise-only interval.
- Unsupported files or preprocessing/write errors use the original audio.
  Prepared files are temporary, and cancellation/completion removes them.
- Encode every 20 ms frame as Opus while recording (`gv_stream_*`): the
  recorder pushes PCM16 as it arrives, each completed 32 ms chunk runs Silero,
  and each frame's Opus packet is kept. Stopping applies the same trim decisions and assembles WebM
  from the kept frames' packets, so the wait no longer grows with recording
  length. Packet k follows source frame k's decision; flush packets follow the
  final frame. Cuts lie inside padded non-speech, so the decoder's state jump
  at a join is not near speech. Linux feeds it from the PulseAudio callback,
  Windows from the WAV writer thread, and macOS by reading the WAV
  AVAudioRecorder appends to (JUNK/fmt/FLLR, then data at 4096 whose size is
  0 until stopped). The stream is used only when it saw exactly the saved WAV's
  samples; otherwise, or when it fails, the WAV is prepared as before.
  `gv_prepare_upload()` runs the same stream over the file, so both paths
  produce identical bytes.
- Encoder failure retains the trimmed
  WAV, or the original if trimming was not needed. Captures shorter than one
  20 ms codec frame retain WAV. Legacy local system STT retains its WAV path.
  Preserve codec lookahead and final sample padding so word endings survive.
- Continuous input remains active when the final text is empty, whitespace-only,
  removed by replacement rules, or a recording is too short. It sends no text or
  Enter and starts the next turn silently. Space is acknowledged with a single
  tone immediately, before transcription; it is not replayed on restart. Esc and real transcription/input errors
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

### 2026-11-27: reference timestamps from an actual long-wait recording

The installed model was confirmed as `gpt-4o-mini-transcribe`. That model does
not supply word timestamps; the app also retains only the response text. Two
saved originals were transcribed once with `whisper-1` solely for analysis,
requesting word/segment timestamps. The installed transcription model and VAD
defaults were not changed. Original audio, words and raw API responses are not
included in this repository.

For the 27.60-second recording, the eight recognized words matched the user's
sentence after whitespace/punctuation normalization. All word spans were between
15.06 and 19.88 seconds (4.82 seconds total); adding 300 ms at each edge yields
5.42 seconds to protect, suggesting about 80.36% potential reduction. This is a
reference estimate rather than an assertion that ASR boundaries are exact.
Median frame RMS was -26.9 dBFS inside the word spans and -36.0 dBFS outside
their padded bounds. Mode 0 classified 20.34 seconds as speech, including 15.32
seconds outside those padded bounds, and the production trim removed nothing.

| WebRTC mode | Classified speech | Speech outside padded reference | Removed with initial 2 s / 300 ms policy |
| --- | ---: | ---: | ---: |
| 0, initial default | 20.34 s | 15.32 s | 0.00 s |
| 1 | 12.00 s | 7.74 s | 3.38 s |
| 2 | 9.64 s | 5.52 s | 5.72 s |
| 3 | 7.50 s | 3.38 s | 5.84 s |

None of these candidates removed a reference word span in this case. Merely
increasing aggressiveness still leaves most waiting time because short false
speech detections split long non-speech runs below the two-second minimum.
Future tuning must evaluate both speech decisions and segmentation against
padded reference spans, and retain the short/quiet-speech regression fixtures.

The other 49.80-second reference had seven zero-duration word spans and fifteen
segments with high no-speech probability. It was excluded as a reliable reference;
absence of recognized words alone must not automatically become deletion ground
truth. Use an original timeline for evaluation: timestamps from a trimmed upload
shift after each cut and cannot directly label the unmodified original.

### 2026-11-27: one-second gaps, speech preservation first

The gap minimum is now 1 second, with the same 300 ms boundary padding and
quality mode 0. Background-relative filtering removes only weak isolated VAD
runs shorter than 200 ms; it does not apply a frame-by-frame amplitude gate.
The recording itself supplies the noise estimate, so no microphone-specific
absolute dB threshold or user preference was added.

An experimental mode-2 amplitude gate shortened the 27.60-second reference to
8.86 seconds and produced the same normalized GPT transcript. It was rejected:
stronger VAD modes lost the beginning of quiet speech mixed with white noise in
the public fixture. Quality mode 0 with the limited impulse filter retained all
annotated words plus 100 ms at gains 0.1 and 0.03 with continuous white noise
(samples within +/-64 PCM16 units). Exact original samples also remain intact
for normal/quiet speech with silent waits and the 200 ms utterance test.
The public fixture's approximate word spans are checked in; no personal audio,
words or raw API responses are included.

With the final policy, the actual reference became 23.64 seconds:
883,244 -> 756,524 WAV bytes (14.35% reduction). A separate request using the
installed `gpt-4o-mini-transcribe` model produced the same normalized sentence.
This modest saving is intentional: one reference cannot establish safe universal
thresholds, and avoiding lost speech takes priority over maximum compression.
The tests also verify that a one-second interior silent gap is shortened, a
half-second gap stays intact, one-second silence skips transcription, and
sub-second recordings pass through. Original recordings remain unchanged.

### 2026-11-27: compressed uploads

Two outdoor originals (21.12 and 21.70 seconds) were submitted with the configured
`gpt-4o-mini-transcribe` model as WAV, 24 kbps Opus/WebM and 16 kbps Opus/WebM.
All six requests succeeded. The 16 kbps FFmpeg reference reduced 675,884 and
694,444 bytes to 47,081 and 47,045 bytes (93.03% / 93.23%). Sentence content was
retained; spacing/particles/endings varied, and the first 16 kbps transcript was
identical to the WAV transcript. These are two observations, not a universal
accuracy claim. Keep the existing quiet-room trim policy; no outdoor threshold
tuning is introduced. Personal audio/transcripts and credentials stay outside
the repository.

The bundled scalar Opus 1.6.1 encoder supplies the same 16 kbps voice-mode/VBR
settings; its bitstream need not match FFmpeg's encoder version byte-for-byte.
WebM contains OpusHead, CodecDelay, SeekPreRoll and final DiscardPadding, with
30-second clusters. Its first outdoor upload was 46,607 bytes (93.10% smaller),
was accepted by the configured STT API, and retained the sentence content with
filler/repetition/particle differences. Local decoding preserved the exact
original sample count, including the final packet and a 30-second cluster boundary.
See `vendor/opus/README.givoice.md` for the pinned source.

The installed Linux app also logged a completed real upload: 2,527,404 original
bytes became 175,028 WebM bytes (93.07% reduction), with 2,277 ms local preparation
and HTTP 200. These payload sizes exclude multipart/transport overhead.

Each readable preparation logs one `audio_prepare` event with `outcome`
(`compressed`, `trimmed`, `unchanged`, `no_speech`, `fallback`), `original_bytes`, `upload_bytes`,
`saved_bytes`, `processing_ms` and `streamed` (1 when the upload came from the
stream encoded while recording). `upload_bytes` is the final WebM/WAV payload,
not measured network traffic or a confirmation of successful upload. Use the
existing transcription HTTP completion logs to distinguish completed requests.
Each analyzed recording also logs one `audio_voice` event on all platforms, taken
from `gv_audio_report()`: durations of the recording, detected voice, upload and
removed voice; background level; mean and deviation of both loudness groups with
their `difference_db` and `separation`; whether they were `split`; and a timeline
of at most 120 `loudness/voice%/sent%` steps. It contains no audio or text, so a
user can send `debug.log` without `recording-*.wav`. Summarize one or many logs
with `scripts/analyze_voice_log.py`. Whether the speaker was cut still needs the
user's report, because loudness alone does not say who spoke.
The combined byte fields include unchanged recordings in the savings denominator.
`compressed` reports the final WebM size, including both any prior trimming and
encoding savings. `trimmed` now means encoding failed but a trimmed WAV survived.

### 2026-11-27: recording-relative stationary background

The initial recording-relative implementation required one-second windows to
stay within 3 dB from minimum to maximum, used periodicity protection, and
required sustained +6 dB foreground contrast. That version's measurements follow;
it was replaced by the simpler averaged-volume policy below.

The public 5.4-second speech fixture mixed with uniform +/-2048 PCM16 noise and
four-second noisy waits became 6.80 seconds rather than the prior 13.40 seconds.
All annotated speech plus 100 ms remained sample-identical. The same protection
passes with gain 0.1, alongside the earlier gain-0.03/low-noise cases and a quiet
sustained 220 Hz vowel between loud noisy waits. Heuristics are project defaults,
not universal speech/noise boundaries; keep adjustment evidence here.

Interleaved seven-run Linux medians for trim-only processing: the 21.12/21.70/
78.98-second outdoor originals added 0.225/0.036/0.412 ms respectively, retaining
their original durations because no confident steady background qualified.
The 27.60-second quiet reference added 0.081 ms, kept its prior 23.64-second
result and preserved the reference word span plus 100 ms. The 13.40-second loud
white-noise fixture added 3.694 ms (3.298 -> 6.992 ms), while shortening to 6.80 s.
These are local CPU measurements, excluding Opus, network and STT latency.

### 2026-12-10: encode while recording

Most of the wait after stopping was Opus encoding, not trimming. On the local
Linux machine a 419.2-second recording spent 102 ms deciding the trim and
8,067 ms encoding the 312.9 seconds that remained; installed-app logs showed
`processing_ms` growing with length (3,578 ms for 183.6 s, 8,136 ms for 419.2 s).
Lower Opus complexity only scaled this (complexity 5: 3,983 ms, 0: 1,488 ms).

The stream moves that work into recording: the same 419.2-second file pushed in
3,201-byte chunks took 11.6 s of CPU spread across recording (about 2.7% of
one core) and 5.2 ms to finish. Decoded lengths matched the trimmed WAV within
the 6.5 ms encoder lookahead when the tail is removed. STT with the configured
`gpt-4o-mini-transcribe` on five recordings: three identical, one with
STT-variant wording, and the 419.2-second one returned only its last phrase;
the previous re-encoding path returned the same text twice, and the original
WAV itself varied between requests. No personal audio or text is stored here.

The trim policy is unchanged. That recording was mostly background around
-33 dBFS fluctuating by about 2 dB: mode 0 VAD marked every frame as speech and
36% of 200 ms blocks exceeded the ×1.5 background, scattered so no one-second
gap remained. A level hysteresis candidate (seed +6 dB) shortened it to 10.8 s
but lost quiet speech in three of nine recordings and was rejected.

## Dependency and checks

`vendor/silero_vad/weights.c` is generated by `tools/silero_weights.py` from
Silero VAD v6.3 `src/silero_vad/data/silero_vad_16k.safetensors`
(https://github.com/snakers4/silero-vad, commit `446da2a`, MIT; LICENSE kept
beside it). Only the weights are reused: `silero_vad.c` reimplements inference
in C11, replacing the STFT filter-bank convolution with an equivalent
Hann-window FFT. The test fixture `tests/data/speech16.wav` is
`tests/data/audio_tiny16.wav` from libfvad
(https://github.com/dpirch/libfvad, commit `532ab666c20d3cfda38bca63abbb0f152706c369`, BSD-3-Clause).
No runtime model download, Python, ONNX Runtime, FFmpeg executable or separately
installed VAD/Opus library is needed. Opus 1.6.1 is bundled alongside the model,
with licenses included in app packaging.

Linux: `bash native/linux/test.sh` runs the common real-audio tests plus local HTTP
tests that verify a trimmed upload and no HTTP request for an all-silent recording.
`bash native/linux/test.sh --turn` checks continuous-input delivery/restart using
fake microphone, transcription, keys, clipboard, cues and output muting.
SwiftPM builds the local GivoiceAudio C package; Cargo uses `cc` to compile it.

### 2026-11-27: simplify to averaged volume after actual road-noise cases

The 115.04-second near-all-noise recording and the 20.68-second recording with
speech near 10–20 s produced no stationary candidates: even their calmest
one-second max/min ranges were 4.17 / 5.33 dB. Their real noise contained momentary
variations, so the stability/periodicity requirements blocked useful trimming.
Remove those checks and the older isolated-impulse filter. Use only the 200 ms
block averages and quieter-half mean (replaced by Silero on 2026-12-10), retaining the one-second
minimum cut and 300 ms boundary padding. The 16 kbps Opus encoding is unchanged.

A +3 dB candidate retained 39.94 / 10.38 seconds and the configured STT returned
the same two final utterances / complete short sentence. It also cut the start of
a quiet word in the earlier 27.60-second reference, so use a more conservative
×1.5 (+1.8 dB) threshold. This keeps that reference word span plus 100 ms and the
short road recording's 11.08–20.30-second word span plus 100 ms sample-identical.
Word timing on the long noisy recording was unreliable and is not deletion
reference data; compare its configured-model text and preserved final audio.

The public fixture tests now use its annotated speech plus 100 ms for exact
pause-length assertions: its original unspoken tail must not accidentally turn
a half-second pause into a multi-second noise gap. Normal/quiet speech samples,
low-gain noisy speech and 200 ms utterances remain protected. A separate bursty
background case puts a 20 ms amplitude spike in every 200 ms and checks that
trimming remains useful without losing annotated speech. Pure-tone periodicity
is no longer a separate classification/protection feature.

Final +1.8 dB results (private recordings are not stored in this repository):

| Original | Retained | Opus/WebM payload | Saving vs original WAV |
| --- | --- | --- | --- |
| 115.04 s | 77.54 s | 167,243 bytes | 95.46% |
| 20.68 s | 13.78 s | 30,398 bytes | 95.41% |
| 27.60 s quiet reference | 19.40 s | 40,658 bytes | 95.40% |

The final WebM uploads succeeded with the configured STT model: the long clip's
normalized transcript matched the original exactly; the short clip retained the
same sentence, with spelled-out numbers rendered as digits. Retained word spans
in the short and quiet-reference recordings remained sample-identical with
100 ms margin. Short background bursts are deliberately allowed to remain.

Seven interleaved trim-only runs measured 30.386 -> 31.161 ms on the 115.04 s
clip and 5.418 -> 5.522 ms on the 20.68 s clip (about 0.8 / 0.1 ms added).
The quiet reference was 7.364 -> 7.319 ms, within run variation. One complete
local preparation, including Opus, took about 2.35 / 0.41 s for the long/short
clips; these are CPU observations, not end-to-end network/STT timings.

### 2026-12-10: replace WebRTC VAD and the volume gate with Silero VAD

WebRTC VAD mode 0 marked nearly every frame of steady room noise as speech, and
the volume gate (×1.5 the quieter-half mean) could not separate noise fluctuating
by about 2 dB. The 419.2-second recording with about 20 seconds of speech still
uploaded 313 seconds. Ten local recordings (1,168 s in total) were compared with
the same 1-second / 300 ms policy, decoding each kept upload with the configured
STT model (private audio and text are not stored here):

| Detector | Retained | Notes |
| --- | --- | --- |
| WebRTC mode 0 + volume gate (previous) | 904 s | 419.2 s recording kept 313 s |
| Silero v6.3, threshold 0.3 (adopted) | 108.5 s | 419.2 s recording kept 8.3 s; no STT result worse than previous |
| Silero v5, threshold 0.3 | 98 s | missed a quiet onset ("아,") |
| TEN VAD | 185 s | trimmed less in this noise; extra license terms and ONNX Runtime |

The two short recordings (6.6 s, 6.4 s) stay untouched. Limits: mumbling only
1–2 dB above the background was cut in one recording (the STT model did not
recognize it in the untrimmed original either), and sung lyrics count as speech,
as before. The C port matched ONNX Runtime decisions on all ten recordings
(0 mismatches). Speed: 419 s of audio in about 1.5 s on the local Linux machine
(about 0.4% of one core while recording); the WAV fallback path now takes about
1 s for 300 s instead of 0.1 s, but streamed uploads decide only at stop. The
public fixture cases all pass unchanged, including 0.03-gain speech in noise and
loud/bursty backgrounds (retained 33% / 42% of those inputs).

### 2026-12-23: drop voices clearly quieter than the speaker

In cafes, Silero also kept other people's speech. In 2,256 local recordings,
phrase levels relative to the loudest phrase formed two groups: 0-6 dB and
around 14 dB, with the fewest near 6-8 dB. The groups were not labelled by
listening; the speaker/bystander reading is an inference from level.
Every fourth recording (581) was replayed locally with the same 1-second /
300 ms trimming:

| Margin | Retained | Recordings changed | Retained, recordings under 30 s |
| --- | ---: | ---: | ---: |
| none (previous) | 7,121 s | 0 | 2,832 s |
| 10 dB | 6,020 s | 225 | 2,750 s |
| 12 dB (used briefly) | 6,208 s | 188 | 2,771 s |
| 14 dB | 6,318 s | 144 | 2,789 s |
| 16 dB | 6,442 s | 89 | 2,806 s |

12 dB leaves room for the speaker's own softer phrases. Transcripts were not
compared, and no recording left the machine. A remark the speaker makes 12 dB
below their loudest voice, or a distant partner in a recorded conversation, can
be cut; originals remain in the log directory.

### 2026-12-23: replace the fixed margin with a line per recording

A fixed 12 dB does not follow the surroundings. 384 local recordings under 30 s
with one uninterrupted utterance were assumed to hold only the speaker. Another
such utterance was inserted, scaled below the first, and the energies replayed:

| Inserted voice | Its speech kept, fixed 12 dB | Per-recording line |
| --- | ---: | ---: |
| -6 dB | 99% | 98% |
| -9 dB | 93% | 29% |
| -12 dB | 59% | 4% |
| -15 dB | 20% | 2% |

The speaker's speech stayed at 99.46% or more, and the utterances alone went from
2,763 s to 2,758 s. The background bound alone kept 93% at -12 dB, so the dip
does most of the separation. This is a level simulation, not real cafe audio
with known speakers, and transcripts were not compared.

### 2026-12-23: two groups by mean and standard deviation

The 6 dB floor of the previous line ignored clearly separate voices that were
closer in level. 300 ms means fluctuate too much to separate them; 3-second
means do not. The same 384 utterances and level simulation, with the two-group
rule alone replacing the background bound and the dip:

| Rule | Inserted -5 dB kept | -7 dB | -9 dB | Speaker-only recordings changed | Their upload |
| --- | ---: | ---: | ---: | ---: | ---: |
| previous line | 99% | 91% | 29% | 10 | 2,763 -> 2,758 s |
| 4 deviations | 17% | 6% | 3% | 65 | 2,558 s |
| 5 deviations (adopted) | 31% | 15% | 5% | 23 | 2,690 s |
| 6 deviations | 49% | 23% | 11% | 7 | 2,746 s |

The speaker's speech kept in the mixtures was 98.76% or more at 5 deviations.
Two real recordings with a neighbour only about 1.5-2 dB below the speaker are
not separated; that is accepted as conversation-level input. Speaking louder
does not avoid a split caused by the speaker's own loud and quiet passages.

The minimum difference was then lowered from 2 to 1.5 dB. In a real 30.2-second
recording the speaker talked only from 10 to 20 s and a neighbour followed until
26 s. The groups were 6.0 deviations apart but just under 2 dB, so the neighbour
was uploaded (15.2 s). At 1.5 dB the upload is 10.6 s and ends at 20.5 s. The
speaker-only recordings changed rise from 23 to 30 of 384 (2,690 -> 2,677 s).

### 2026-12-23: keep soft speech in quiet rooms

Alone in a quiet room (-34 dB) the user started at -18 dB and continued at
-22 dB; the split removed the last 5.9 s although it was 11 dB above the
background. Now the quieter group is removed only when it is nearer the
background than the main speaker (`audio_voice v=2`). In the latest 260 real
recordings, splits fell from 30 to 13. All nine from the noisy cafe session
(background above -26 dB) were unchanged; the 17 no longer split had
backgrounds of -28.9 dB or lower. Who spoke in them was not labelled.
The earlier 384-utterance level simulation predates this rule. A neighbour who
is clearly audible in an otherwise quiet room is now uploaded.

## Checking the last word of a live transcript

All desktop capture paths use `gv_stream_speech_map` before finishing the stream.
The snapshot applies the same waveform detection and speaker loudness analysis
as file uploads to each 20 ms frame, before any pauses are trimmed. This leaves
the original upload intact for fallback.

For Scribe realtime, check the last word of the last matching timestamp event
at delivery, even when the segment was committed before release. Remove that
word if its alignment is empty or lacks valid start/end times, or if no speech
frame overlaps its interval. There is no vocabulary or duration cutoff. A
missing timestamp event, unavailable audio for a timed word, or unrelated
response does not justify deleting text. Interim text is never filtered by
spelling. After release wait for the final result before publishing changes.

The previous duration rule was retired on 2026-12-31. It missed longer
hallucinations and could hide short spoken replies.

On 2026-12-30, one replay each of 28 recordings produced 20 unwanted final
syllables. Seven had empty word lists and 13 lasted 1–80 ms, including cases
above the initial 50 ms ceiling. We raised the ceiling first to 100 ms and
then to 150 ms to allow more variation while keeping a 30 ms margin below
the shortest spoken Korean control (180–220 ms). Replays
can vary and a short utterance missed by the detector may still be lost.
