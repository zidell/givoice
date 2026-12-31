"""Bundled Silero VAD + shared trimming; no user microphone or network."""
import array
import ctypes
import io
import json
import math
from pathlib import Path
import random
import struct
import sys
import time
import wave

library = ctypes.CDLL(sys.argv[1])
library.gv_trim_wav.argtypes = [ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_size_t)]
library.gv_audio_free.argtypes = [ctypes.c_void_p]
library.gv_audio_report.restype = ctypes.c_char_p
for name in ('gv_prepare_upload', 'gv_encode_webm'):
    getattr(library, name).argtypes = library.gv_trim_wav.argtypes
library.gv_stream_new.restype = ctypes.c_void_p
library.gv_stream_push.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_size_t]
library.gv_stream_samples.argtypes = [ctypes.c_void_p]
library.gv_stream_samples.restype = ctypes.c_size_t
library.gv_stream_speech_map.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
library.gv_stream_speech_map.restype = ctypes.c_size_t

def speech_map(stream):
    count = (library.gv_stream_samples(stream) + 319) // 320
    flags = ctypes.create_string_buffer(count)
    assert library.gv_stream_speech_map(stream, flags, count) == count
    return flags.raw

library.gv_stream_finish.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_size_t)]
library.gv_stream_free.argtypes = [ctypes.c_void_p]

def wav(pcm, rate=16000):
    output = io.BytesIO()
    with wave.open(output, 'wb') as target:
        target.setparams((1, 2, rate, 0, 'NONE', ''))
        target.writeframes(pcm)
    return output.getvalue()

def trim(data):
    # Check immutable input as well as output ownership on every path.
    original = ctypes.create_string_buffer(data)
    output = ctypes.c_void_p()
    size = ctypes.c_size_t()
    status = library.gv_trim_wav(original, len(data), ctypes.byref(output), ctypes.byref(size))
    assert original.raw[:-1] == data
    result = ctypes.string_at(output, size.value) if output.value else None
    library.gv_audio_free(output)
    if status != 1:
        assert result is None and size.value == 0
    if result:
        with wave.open(io.BytesIO(result), 'rb') as audio:
            assert (audio.getframerate(), audio.getnchannels(), audio.getsampwidth()) == (16000, 1, 2)
            assert audio.getnframes() * 2 + 44 == len(result)
    return status, result

with wave.open(sys.argv[2], 'rb') as source:
    speech = source.readframes(source.getnframes())
# The upstream file has an unspoken tail after its annotated words. Test pause
# lengths with speech +100 ms, not that tail accidentally added to every gap.
reference = json.loads(Path(sys.argv[2]).with_suffix('.word-spans.json').read_text())
last_word = max(end for start, end in reference['word_spans'])
protected_end = math.ceil((last_word + .1) * 16000) * 2
speech = speech[:protected_end]
stream = library.gv_stream_new()
assert stream and not speech_map(stream)
assert library.gv_stream_push(stream, speech, len(speech)) == 0
assert any(speech_map(stream)[-50:])
assert library.gv_stream_push(stream, bytes(64000), 64000) == 0
assert not any(speech_map(stream)[-90:])
assert library.gv_stream_push(stream, speech, len(speech)) == 0
assert any(speech_map(stream)[-50:])
library.gv_stream_free(stream)
assert trim(wav(speech))[0] == 0
assert trim(wav(bytes(16000)))[0] == 0  # Don't classify/truncate sub-second utterances.
assert trim(wav(bytes(32000)))[0] == 2  # One second of silence is enough to skip input.
assert trim(wav(bytes(300 * 32000)))[0] == 2

for gain in (1, 0.1):
    samples = array.array('h', speech)
    if sys.byteorder != 'little':
        samples.byteswap()
    quiet = array.array('h', [round(sample * gain) for sample in samples])
    if sys.byteorder != 'little':
        quiet.byteswap()
    pcm = quiet.tobytes()
    original = wav(bytes(150 * 32000) + pcm + bytes(150 * 32000))
    started = time.perf_counter()
    status, result = trim(original)
    elapsed = time.perf_counter() - started
    assert status == 1 and len(result) < len(original) / 20
    assert pcm in result[44:]  # Every original sample, including quiet word edges.
    print(f'PASS: speech gain={gain}: {len(original)} -> {len(result)} bytes, {elapsed:.3f}s')

# Short pauses and short leading/trailing silence must remain untouched.
assert trim(wav(bytes(16000) + speech + bytes(16000)))[0] == 0
assert trim(wav(speech + bytes(16000) + speech))[0] == 0
one_second_gap = wav(speech + bytes(32000) + speech)
status, result = trim(one_second_gap)
assert status == 1 and len(result) <= len(one_second_gap) - 9600
assert result[44:].count(speech) == 2
status, result = trim(wav(speech + bytes(300 * 32000) + speech))
assert status == 1 and len(result) < len(speech) * 2 + 32000
assert result[44:].count(speech) == 2

# Low-level white noise need not be literally zero to be reduced.
randomizer = random.Random(1234)
noise = b''.join(struct.pack('<h', randomizer.randint(-20, 20)) for _ in range(80000)) * 60
status, result = trim(wav(noise))
assert status == 2 or (status == 1 and len(result) < len(noise) / 100)

# Speech remains intact with continuous background noise and lower speech gain.
reference = json.loads(Path(sys.argv[2]).with_suffix('.word-spans.json').read_text())
last_word = max(end for start, end in reference['word_spans'])
protected_end = math.ceil((last_word + .1) * 16000) * 2
for gain in (.1, .03):
    samples = array.array('h', speech)
    if sys.byteorder != 'little': samples.byteswap()
    mixed = array.array('h', [round(value * gain) + randomizer.randint(-64, 64) for value in samples])
    if sys.byteorder != 'little': mixed.byteswap()
    mixed_pcm = mixed.tobytes()
    waiting_noise = b''.join(struct.pack('<h', randomizer.randint(-64, 64)) for _ in range(16000 * 3))
    status, result = trim(wav(waiting_noise + mixed_pcm + waiting_noise))
    assert status == 1 and mixed_pcm[:protected_end] in result[44:]
# The fixture's remaining tail is unspoken audio; preserving that noise is not a goal.

# Loud stationary background is not speech: trim it without cutting annotated
# speech, even when microphone gain changes together.
rng = random.Random(129)
loud_wait = array.array('h', [rng.randint(-2048, 2048) for _ in range(16000 * 4)])
speech_samples = array.array('h', speech)
if sys.byteorder != 'little': speech_samples.byteswap()
mixed_samples = array.array('h', [s + rng.randint(-2048, 2048) for s in speech_samples])
for gain in (1, .1):
    def scaled(values):
        pcm = array.array('h', [round(v * gain) for v in values])
        if sys.byteorder != 'little': pcm.byteswap()
        return pcm.tobytes()
    mixed_pcm = scaled(mixed_samples)
    original = wav(scaled(loud_wait) + mixed_pcm + scaled(loud_wait))
    status, result = trim(original)
    assert status == 1 and len(result) < len(original) * .7
    assert mixed_pcm[:protected_end] in result[44:], 'Adaptive trim cut annotated speech'

# Brief amplitude spikes are not speech either: every 200 ms includes a 20 ms
# noise burst, so no stationary one-second run exists.
varying_wait = array.array('h', [value * (2 if i % 3200 < 320 else 1)
                                for i, value in enumerate(loud_wait)])
if sys.byteorder != 'little': varying_wait.byteswap()
mixed_pcm = mixed_samples.tobytes()
if sys.byteorder != 'little':
    copy = array.array('h', mixed_samples)
    copy.byteswap()
    mixed_pcm = copy.tobytes()
original = wav(varying_wait.tobytes() + mixed_pcm + varying_wait.tobytes())
status, result = trim(original)
assert status == 1 and len(result) < len(original) * .7
assert mixed_pcm[:protected_end] in result[44:]

# A nearby voice clearly below the loudest one is dropped when it stands apart
# and sinks toward the background; in a quiet room, similar levels, soft speech beside loud speech, and quiet-only input stay.
def at_gain(gain):
    values = array.array('h', speech)
    if sys.byteorder != 'little': values.byteswap()
    values = array.array('h', [round(value * gain) for value in values])
    if sys.byteorder != 'little': values.byteswap()
    return values.tobytes()
nearby, similar, gap = at_gain(.1), at_gain(.9), bytes(3 * 32000)
def noise_gap(gain):  # 3 seconds of background, 3 dB below speech at that gain.
    values = array.array('h', at_gain(gain))
    if sys.byteorder != 'little': values.byteswap()
    limit = round(math.sqrt(3 * sum(value * value for value in values) / len(values)) * .7)
    values = array.array('h', [rng.randint(-limit, limit) for _ in range(3 * 16000)])
    if sys.byteorder != 'little': values.byteswap()
    return values.tobytes()
near_gap = noise_gap(.1)
status, result = trim(wav(nearby + near_gap + speech + near_gap + nearby))
assert status == 1 and speech in result[44:] and len(result) < len(speech) + 3 * 32000
status, result = trim(wav(similar + gap + speech))
assert status == 1 and speech in result[44:] and similar in result[44:]
# The line follows each recording: a 6 dB quieter voice is separated as well.
closer = at_gain(.5)
close_gap = noise_gap(.5)
status, result = trim(wav(closer + close_gap + speech + close_gap + closer))
assert status == 1 and speech in result[44:] and len(result) < len(speech) + 3 * 32000
# The same levels in a quiet room are one speaker trailing off: keep everything.
status, result = trim(wav(speech + gap + closer))
assert status == 1 and speech in result[44:] and closer in result[44:]
quiet_gap = noise_gap(.02)
status, result = trim(wav(speech + quiet_gap + closer))
assert status == 1 and speech in result[44:] and closer in result[44:]
status, result = trim(wav(gap + nearby + gap))
assert status == 1 and nearby in result[44:]
ending = at_gain(.1)[32000:38400]  # 200 ms, directly after the loud voice.
status, result = trim(wav(speech + ending + gap))
assert status == 1 and speech + ending in result[44:]
# A loud click must not become the reference and erase the actual speech.
click = struct.pack('<h', 30000) * 1600
status, result = trim(wav(click + gap + nearby + gap))
assert status == 1 and nearby in result[44:]
# Diagnostic numbers describe the decision without audio or text.
def report(pcm):
    status, result = trim(wav(pcm))
    fields = dict(item.split('=', 1) for item in library.gv_audio_report().decode().split())
    return status, result, fields
status, result, fields = report(closer + close_gap + speech + close_gap + closer)
assert fields['split'] == '1' and float(fields['separation']) >= 5 and 5 < float(fields['difference_db']) < 7
assert int(fields['removed_voice_ms']) > 0 and int(fields['sent_ms']) == round((len(result) - 44) / 32)  , fields
assert len(fields['timeline'].split(',')) == math.ceil(int(fields['duration_ms']) / int(fields['step_ms']))
status, result, fields = report(bytes(300 * 32000))
assert status == 2 and fields['sent_ms'] == fields['voice_ms'] == '0' and fields['split'] == '0'
status, result, fields = report(speech * 600)  # 30 minutes stays one bounded line.
assert len(fields['timeline'].split(',')) <= 120 and len(library.gv_audio_report()) < 2047
trim(wav(bytes(16000)))
assert library.gv_audio_report() == b''  # Too short to analyze; no stale numbers.
print('PASS: distant quieter voice removed; similar, adjacent and quiet-only speech kept')

# RIFF chunk offsets, alignment and final partial frames.
extra = wav(bytes(96000) + speech + bytes(96000))
with_metadata = extra[:12] + b'JUNK' + struct.pack('<I', 3) + b'abc\0' + extra[12:]
with_metadata = with_metadata[:4] + struct.pack('<I', len(with_metadata) - 8) + with_metadata[8:]
assert trim(with_metadata)[0] == 1
fmt = extra[20:36]
extensible = struct.pack('<H', 0xfffe) + fmt[2:] + struct.pack('<HHI', 22, 16, 4)
extensible += bytes.fromhex('0100000000001000800000aa00389b71')
extended_wav = extra[:12] + b'fmt ' + struct.pack('<I', 40) + extensible + extra[36:]
extended_wav = extended_wav[:4] + struct.pack('<I', len(extended_wav) - 8) + extended_wav[8:]
assert trim(extended_wav)[0] == 1
assert trim(wav(speech + bytes(96002)))[0] == 1
word = speech[32000:38400]
status, result = trim(wav(bytes(96000) + word + bytes(96000)))
assert status == 1 and word in result[44:]
assert trim(wav(speech, 48000))[0] == -1
for malformed in (b'', b'RIFF', wav(speech)[:-1], b'garbage' * 100):
    assert trim(malformed)[0] == -1
# Streaming while recording must equal preparing the saved WAV, for any chunking.
def call(function, data):
    output, size = ctypes.c_void_p(), ctypes.c_size_t()
    status = function(data, len(data), ctypes.byref(output), ctypes.byref(size))
    result = ctypes.string_at(output, size.value) if output.value else None
    library.gv_audio_free(output)
    return status, result

def streamed(pcm, step):
    stream = library.gv_stream_new()
    for at in range(0, len(pcm), step):
        assert library.gv_stream_push(stream, pcm[at:at + step], len(pcm[at:at + step])) == 0
    assert library.gv_stream_samples(stream) == len(pcm) // 2
    assert speech_map(stream) == speech_map(stream)
    output, size = ctypes.c_void_p(), ctypes.c_size_t()
    status = library.gv_stream_finish(stream, ctypes.byref(output), ctypes.byref(size))
    result = ctypes.string_at(output, size.value) if output.value else None
    library.gv_audio_free(output)
    assert library.gv_stream_push(stream, b'\0\0', 2) == -1  # Finished streams reject audio.
    library.gv_stream_free(stream)
    return status, result

cases = {'trimmed': speech + bytes(20 * 32000) + speech, 'untrimmed': speech,
         'partial frame': speech + bytes(96002), 'silence': bytes(20 * 32000)}
for label, pcm in cases.items():
    expected = call(library.gv_prepare_upload, wav(pcm))
    assert expected[0] in (2, 3), (label, expected[0])
    for step in ((1,) if len(pcm) < 400000 else ()) + (641, 3201, len(pcm)):
        assert streamed(pcm, step) == expected, (label, step)
assert call(library.gv_encode_webm, wav(speech)) == (1, call(library.gv_prepare_upload, wav(speech))[1])
started = time.perf_counter()
assert streamed(bytes(16000 * 2 * 60) + speech, 3200)[0] == 3
print(f'PASS: streamed uploads equal WAV preparation for 1-byte/odd/whole chunks, partial frames, silence; 60 s stream {time.perf_counter() - started:.2f}s CPU while recording')
assert streamed(b'\1' * 638, 638) == (-1, None)  # Sub-frame captures keep the WAV path.
print('PASS: silence, real/quiet speech preservation, loud/bursty background at two gains, long/short gaps, metadata, malformed WAV, immutable originals')
