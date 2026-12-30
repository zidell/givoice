#!/usr/bin/env python3
"""Exercise native libcurl multipart uploads against a local server, never an STT API."""
import email.parser
import email.policy
import http.server
import json
import os
import pathlib
import struct
import subprocess
import sys
import threading
import tempfile
import re
import wave

requests = []
failures = []

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        key=self.headers.get('xi-api-key') or self.headers.get('Authorization', '').removeprefix('Bearer ')
        if key=='gsk_denied':
            self.send_response(403);self.end_headers();self.wfile.write(b'PRIVATE SERVER DETAIL');return
        if 'xi-api-key' not in self.headers and 'Authorization' not in self.headers:
            body_schema = {'$ref': '#/components/schemas/Upload'}
            content = {'multipart/form-data': {'schema': body_schema}}
            model = {'examples':['scribe_v3','scribe_v4_live','voice_other','scribe_v4_realtime',42],
                     'enum':['scribe_v4','scribe_v4']}
            body = {'paths':{'/v1/speech-to-text':{'post':{'requestBody':{'content':content}}}},
                    'components':{'schemas':{'Upload':{'properties':{'model_id':model}}}}}
        elif key=='gsk_fixture': body={'data':[{'id':'whisper-large-v3-turbo'}, {'id':'llama-3'}, {'id':'whisper-large-v3'}]}
        else: body={'data':[{'id':'gpt-4o-transcribe'}, {'id':'gpt-4o-mini-transcribe'}, {'id':'whisper-1'}, {'id':'gpt-4o'}, {'id':'gpt-4o-mini-transcribe-2025-01-01'}, {'id':'gpt-realtime-transcribe'}, {'id':'gpt-4o-transcribe'}, {'id':42}]}
        self.send_response(200);self.end_headers();self.wfile.write(json.dumps(body).encode())

    def do_POST(self):
        try:
            data = self.rfile.read(int(self.headers['Content-Length']))
            message = email.parser.BytesParser(policy=email.policy.default).parsebytes(
                ('Content-Type: ' + self.headers['Content-Type'] + '\r\n\r\n').encode() + data)
            fields = {}
            for part in message.iter_parts():
                fields.setdefault(part.get_param('name', header='content-disposition'), []).append(part.get_payload(decode=True))
            eleven = 'model_id' in fields
            assert ('model' in fields) != eleven
            assert self.headers.get('xi-api-key') == 'sk_fixture' if eleven else self.headers.get('Authorization') in ('Bearer gsk_fixture', 'Bearer sk-fixture')
            assert fields['language_code' if eleven else 'language'] == [b'ko']
            assert fields['keyterms'] == [b'Givoice', '우분투'.encode()] if eleven else fields['prompt'] == ['고유명사 표기 참고: Givoice, 우분투'.encode()]
            audio = fields['file'][0]
            file_part = next(part for part in message.iter_parts()
                             if part.get_param('name', header='content-disposition') == 'file')
            assert file_part.get_content_type() == 'audio/webm'
            assert file_part.get_filename().endswith('.webm')
            assert audio[:4] == bytes.fromhex('1a45dfa3')
            assert b'A_OPUS' in audio and b'OpusHead' in audio
            model = fields['model_id' if eleven else 'model'][0].decode()
            if model in ('scribe_v3', 'scribe_v2', 'scribe_v2_medical'):
                assert fields['no_verbatim'] == [b'true']
            else:
                assert 'no_verbatim' not in fields
            requests.append((model, len(audio)))
            status = 401 if model == 'mock-http-error' else 200
            body = {'text': '  안녕 [noise] 우분투  '}
            if model == 'mock-missing':
                body = {'other': 'missing'}
            if model == 'mock-array':
                body = {'text': ['invalid']}
            if model == 'mock-http-error':
                body = {'error': 'PRIVATE SERVER DETAIL'}
            raw = b'not-json' if model == 'mock-invalid' else json.dumps(body).encode()
            self.send_response(status)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Content-Length', str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
        except Exception as error:
            failures.append(repr(error))
            self.send_error(500)

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
log_dir = tempfile.TemporaryDirectory(prefix='givoice-audio-log-test-')
speech_fixture = pathlib.Path(log_dir.name) / 'speech.wav'
with wave.open(str(pathlib.Path(__file__).resolve().parents[2] / 'shared/audio/tests/data/speech16.wav'), 'rb') as source:
    parameters, pcm = source.getparams(), source.readframes(source.getnframes())
with wave.open(str(speech_fixture), 'wb') as target:
    target.setparams(parameters)
    target.writeframes(pcm)
env = dict(os.environ, GIVOICE_TEST_ENDPOINT=f'http://127.0.0.1:{server.server_port}/transcribe',
           GIVOICE_TEST_LOG_DIR=log_dir.name,
           GIVOICE_SPEECH_FIXTURE=str(speech_fixture))
binary = str(pathlib.Path(sys.argv[1]).resolve())

def run(key, model, size='small', success=True):
    result = subprocess.run([binary, key, model, size], env=env, text=True, capture_output=True, timeout=30)
    assert (result.returncode == 0) == success, (result.returncode, result.stderr)
    if success and size == 'silent':
        assert not result.stdout.strip()
    elif success:
        assert result.stdout.strip() == '안녕 우분투'
    assert 'PRIVATE SERVER DETAIL' not in result.stderr
    assert key not in result.stderr

try:
    for key in ('gsk_fixture', 'sk-fixture', 'sk_fixture'):
        run(key, 'mock-ok')
    for model in ('scribe_v3', 'scribe_v2', 'scribe_v2_medical', 'scribe_v1'):
        run('sk_fixture', model)
    run('gsk_fixture', 'mock-large', 'large')
    chunks = [n for model, n in requests if model == 'mock-large']
    assert len(chunks) == 1 and sum(chunks) < 25 * 1024 * 1024 / 10
    for model in ('mock-http-error', 'mock-missing', 'mock-array', 'mock-invalid'):
        run('gsk_fixture', model, success=False)
    for key, expected in (
        ('sk-fixture', ['gpt-4o-mini-transcribe','gpt-4o-transcribe','whisper-1']),
        ('sk_fixture', ['scribe_v1','scribe_v2','scribe_v2_medical','scribe_v2_realtime','scribe_v3','scribe_v3_live','scribe_v4']),
        ('gsk_fixture', ['whisper-large-v3','whisper-large-v3-turbo'])):
        result=subprocess.run([binary,key,'unused','models'],env=env,text=True,capture_output=True,timeout=30)
        assert result.returncode==0, result.stderr
        assert result.stdout.splitlines()==expected, result.stdout
    denied=subprocess.run([binary,'gsk_denied','unused','models'],env=env,text=True,capture_output=True,timeout=30)
    assert denied.returncode==1 and '403' in denied.stderr and 'PRIVATE' not in denied.stderr and 'gsk_denied' not in denied.stderr
    before = len(requests)
    run('gsk_fixture', 'mock-silent', 'silent')
    assert len(requests) == before, 'Silence-only recording must not reach the server'
    run('gsk_fixture', 'mock-trimmed', 'trimmed')
    sizes = [n for model, n in requests if model == 'mock-trimmed']
    assert len(sizes) == 1 and 1000 < sizes[0] < 21000, sizes
    # Audio encoded while recording must produce the same upload without WAV preparation.
    run('gsk_fixture', 'mock-streamed', 'streamed')
    run('gsk_fixture', 'mock-streamed-partial', 'streamed-partial')
    streamed_sizes = [n for model, n in requests if model == 'mock-streamed']
    assert streamed_sizes == sizes, (streamed_sizes, sizes)
    assert len([n for model, n in requests if model == 'mock-streamed-partial']) == 1
    logs = (pathlib.Path(log_dir.name) / 'debug.log').read_text()
    streamed_flags = re.findall(r'audio_prepare outcome=compressed .* streamed=(\d)', logs)
    assert streamed_flags[-2:] == ['1', '0'], streamed_flags
    assert re.search(r'audio_voice v=2 duration_ms=\d+ voice_ms=\d+ sent_ms=\d+ .*timeline=', logs), logs[-2000:]
    events = re.findall(r'audio_prepare outcome=(\w+) original_bytes=(\d+) upload_bytes=(\d+) saved_bytes=(\d+) processing_ms=([\d.]+)', logs)
    assert {'compressed', 'no_speech'} <= {event[0] for event in events}, events
    for outcome, original, upload, saved, elapsed in events:
        assert int(saved) == max(0, int(original) - int(upload))
        if outcome == 'unchanged': assert original == upload
        if outcome == 'compressed': assert int(upload) < int(original)
        if outcome == 'no_speech': assert int(upload) == 0
    assert all(key not in logs for key in ('gsk_fixture', 'sk-fixture', 'sk_fixture'))
    assert not failures, failures
    print('PASS: all three providers, Korean multipart fields, compressed Opus/WebM uploads, large WAV fits one request, HTTP errors, malformed responses, secret redaction, provider model lists/filtering, trimmed/compressed upload, streamed upload and incomplete-stream fallback, no-speech request skipped')
finally:
    server.shutdown()
    server.server_close()
    log_dir.cleanup()
