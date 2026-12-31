use crate::settings::{Provider, Settings};
use serde_json::Value;
use std::{
    ffi::c_void,
    fs::File,
    io::{Read, Write},
    path::{Path, PathBuf},
    ptr,
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};
use windows_sys::Win32::Networking::WinHttp::*;

struct Internet(*mut c_void);

impl Internet {
    fn new(handle: *mut c_void) -> Result<Self, String> {
        if handle.is_null() {
            Err(std::io::Error::last_os_error().to_string())
        } else {
            Ok(Self(handle))
        }
    }
}

impl Drop for Internet {
    fn drop(&mut self) {
        unsafe {
            WinHttpCloseHandle(self.0);
        }
    }
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(Some(0)).collect()
}

enum Body<'a> {
    Empty,
    File {
        prefix: &'a [u8],
        path: &'a Path,
        suffix: &'a [u8],
    },
}

unsafe fn write_data(handle: *mut c_void, data: &[u8]) -> Result<(), String> {
    for chunk in data.chunks(64 * 1024) {
        let mut written = 0u32;
        if WinHttpWriteData(
            handle,
            chunk.as_ptr().cast(),
            chunk.len() as u32,
            &mut written,
        ) == 0
        {
            return Err(std::io::Error::last_os_error().to_string());
        }
        if written as usize != chunk.len() {
            return Err("요청 데이터를 모두 보내지 못했습니다.".into());
        }
    }
    Ok(())
}

fn request(
    host: &str,
    path: &str,
    method: &str,
    key: Option<&str>,
    openai_compatible: bool,
    body: Body<'_>,
    content_type: Option<&str>,
) -> Result<(u32, Vec<u8>), String> {
    unsafe {
        let session = Internet::new(WinHttpOpen(
            wide("Givoice/0.1").as_ptr(),
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            ptr::null(),
            ptr::null(),
            0,
        ))?;
        WinHttpSetTimeouts(session.0, 10_000, 10_000, 60_000, 60_000);
        let connection = Internet::new(WinHttpConnect(
            session.0,
            wide(host).as_ptr(),
            INTERNET_DEFAULT_HTTPS_PORT,
            0,
        ))?;
        let handle = Internet::new(WinHttpOpenRequest(
            connection.0,
            wide(method).as_ptr(),
            wide(path).as_ptr(),
            ptr::null(),
            ptr::null(),
            ptr::null(),
            WINHTTP_FLAG_SECURE,
        ))?;
        let mut headers = match key {
            None => String::new(),
            Some(key) if openai_compatible => format!("Authorization: Bearer {key}\r\n"),
            Some(key) => format!("xi-api-key: {key}\r\n"),
        };
        if let Some(content_type) = content_type {
            headers.push_str(&format!("Content-Type: {content_type}\r\n"));
        }
        let header = wide(&headers);
        let length = match &body {
            Body::Empty => 0,
            Body::File {
                prefix,
                path,
                suffix,
            } => {
                let size = std::fs::metadata(path).map_err(|e| e.to_string())?.len();
                u32::try_from(prefix.len() as u64 + size + suffix.len() as u64)
                    .map_err(|_| "녹음 파일이 너무 큽니다".to_string())?
            }
        };
        if WinHttpSendRequest(
            handle.0,
            header.as_ptr(),
            (header.len() - 1) as u32,
            ptr::null(),
            0,
            length,
            0,
        ) == 0
        {
            return Err(std::io::Error::last_os_error().to_string());
        }
        if let Body::File {
            prefix,
            path,
            suffix,
        } = body
        {
            write_data(handle.0, prefix)?;
            let mut file = File::open(path).map_err(|e| e.to_string())?;
            let mut chunk = [0u8; 64 * 1024];
            loop {
                let count = file.read(&mut chunk).map_err(|e| e.to_string())?;
                if count == 0 {
                    break;
                }
                write_data(handle.0, &chunk[..count])?;
            }
            write_data(handle.0, suffix)?;
        }
        if WinHttpReceiveResponse(handle.0, ptr::null_mut()) == 0 {
            return Err(std::io::Error::last_os_error().to_string());
        }
        let mut status = 0u32;
        let mut size = std::mem::size_of::<u32>() as u32;
        if WinHttpQueryHeaders(
            handle.0,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            ptr::null(),
            (&mut status as *mut u32).cast(),
            &mut size,
            ptr::null_mut(),
        ) == 0
        {
            return Err(std::io::Error::last_os_error().to_string());
        }
        let mut result = Vec::new();
        loop {
            let mut chunk = [0u8; 8192];
            let mut read = 0u32;
            if WinHttpReadData(
                handle.0,
                chunk.as_mut_ptr().cast(),
                chunk.len() as u32,
                &mut read,
            ) == 0
            {
                return Err(std::io::Error::last_os_error().to_string());
            }
            if read == 0 {
                break;
            }
            result.extend_from_slice(&chunk[..read as usize]);
            let limit = if key.is_none() { 16 } else { 4 };
            if result.len() > limit * 1024 * 1024 {
                return Err("서버 응답이 너무 큽니다".into());
            }
        }
        Ok((status, result))
    }
}

fn multipart(settings: &Settings, provider: Provider, boundary: &str, format: &str) -> (Vec<u8>, Vec<u8>) {
    let mut result = Vec::with_capacity(1024);
    let mut field = |name: &str, value: &str| {
        result.extend_from_slice(format!("--{boundary}\r\nContent-Disposition: form-data; name=\"{name}\"\r\n\r\n{value}\r\n").as_bytes());
    };
    if provider.openai_compatible() {
        let model = if provider == Provider::Groq {
            &settings.groq_model
        } else {
            &settings.openai_model
        };
        field("model", model);
        field("language", &settings.language);
        if !settings.keyterms.is_empty() {
            field(
                "prompt",
                &format!("고유명사 표기 참고: {}", settings.keyterms.join(", ")),
            );
        }
    } else {
        field("model_id", &settings.elevenlabs_model);
        field("language_code", &settings.language);
        for term in &settings.keyterms {
            field("keyterms", term);
        }
        if Settings::supports_no_verbatim(&settings.elevenlabs_model) {
            field(
                "no_verbatim",
                if settings.no_verbatim {
                    "true"
                } else {
                    "false"
                },
            );
        }
    }
    result.extend_from_slice(format!("--{boundary}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"recording.{format}\"\r\nContent-Type: audio/{format}\r\n\r\n").as_bytes());
    (result, format!("\r\n--{boundary}--\r\n").into_bytes())
}

struct TemporaryChunk(PathBuf);

impl Drop for TemporaryChunk {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.0);
    }
}

extern "C" {
    fn gv_stream_new() -> *mut c_void;
    fn gv_stream_push(stream: *mut c_void, pcm: *const u8, bytes: usize) -> i32;
    fn gv_stream_samples(stream: *const c_void) -> usize;
    fn gv_stream_speech_map(stream: *const c_void, out: *mut u8, capacity: usize) -> usize;
    fn gv_stream_finish(stream: *mut c_void, output: *mut *mut u8, output_size: *mut usize) -> i32;
    fn gv_stream_free(stream: *mut c_void);
    fn gv_trim_wav(input: *const u8, size: usize, output: *mut *mut u8, output_size: *mut usize) -> i32;
    fn gv_prepare_upload(input: *const u8, size: usize, output: *mut *mut u8, output_size: *mut usize) -> i32;
    fn gv_audio_free(memory: *mut c_void);
    fn gv_audio_report() -> *const std::ffi::c_char;
}

/// Shared C upload stream fed by the recorder's writer thread: each 20 ms
/// frame is analyzed and Opus-encoded while recording, so stopping only
/// assembles the upload. Used by one thread at a time.
pub struct UploadStream(*mut c_void);
unsafe impl Send for UploadStream {}

impl UploadStream {
    pub fn new() -> Option<Self> {
        let stream = unsafe { gv_stream_new() };
        (!stream.is_null()).then_some(Self(stream))
    }
    pub fn push(&mut self, samples: &[i16]) -> bool {
        let bytes: Vec<u8> = samples.iter().flat_map(|sample| sample.to_le_bytes()).collect();
        unsafe { gv_stream_push(self.0, bytes.as_ptr(), bytes.len()) == 0 }
    }
    pub(crate) fn samples(&self) -> usize { unsafe { gv_stream_samples(self.0) } }
    pub(crate) fn speech_map(&self) -> Vec<u8> {
        let mut speech = vec![0; self.samples().div_ceil(320)];
        let count = unsafe { gv_stream_speech_map(self.0, speech.as_mut_ptr(), speech.len()) };
        speech.truncate(count);
        speech
    }
}

impl Drop for UploadStream {
    fn drop(&mut self) { unsafe { gv_stream_free(self.0) } }
}

enum PreparedAudio { Original, Trimmed(TemporaryChunk), NoSpeech }

fn prepare_audio(path: &Path, compress: bool, upload: Option<UploadStream>) -> PreparedAudio {
    let started = Instant::now();
    let mut output = ptr::null_mut();
    let mut size = 0;
    let mut status = -1;
    let mut original_len = 0;
    let mut streamed = false;
    // Use the stream only if it saw every sample of the saved WAV.
    if let (true, Some(upload)) = (compress, upload.as_ref()) {
        if let Ok(reader) = hound::WavReader::open(path) {
            if reader.len() as usize == upload.samples() {
                original_len = std::fs::metadata(path).map(|meta| meta.len() as usize).unwrap_or(0);
                status = unsafe { gv_stream_finish(upload.0, &mut output, &mut size) };
                streamed = status == 2 || status == 3;
            }
        }
    }
    drop(upload);
    if !streamed {
        let original = match std::fs::read(path) {
            Ok(bytes) => bytes,
            Err(error) => {
                crate::debug_log::log(|| format!("audio_prepare read failed kind={:?}", error.kind()));
                return PreparedAudio::Original;
            }
        };
        original_len = original.len();
        status = unsafe {
            if compress { gv_prepare_upload(original.as_ptr(), original.len(), &mut output, &mut size) }
            else { gv_trim_wav(original.as_ptr(), original.len(), &mut output, &mut size) }
        };
    }
    if status == 2 {
        log_audio_preparation("no_speech", original_len, 0, started, streamed);
        return PreparedAudio::NoSpeech;
    }
    if status != 1 && status != 3 {
        unsafe { gv_audio_free(output.cast()); }
        log_audio_preparation(if status == 0 { "unchanged" } else { "fallback" }, original_len, original_len, started, streamed);
        return PreparedAudio::Original;
    }
    let prepared = (|| -> std::io::Result<TemporaryChunk> {
        let format = if status == 3 { "webm" } else { "wav" };
        let path = std::env::temp_dir().join(format!("givoice-{}-{}-upload.{format}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_nanos()));
        let mut file = std::fs::OpenOptions::new().write(true).create_new(true).open(&path)?;
        let temporary = TemporaryChunk(path);
        let written = file.write_all(unsafe { std::slice::from_raw_parts(output, size) });
        drop(file);
        written?;
        Ok(temporary)
    })();
    unsafe { gv_audio_free(output.cast()); }
    log_audio_preparation(if prepared.is_ok() { if status == 3 { "compressed" } else { "trimmed" } } else { "fallback" }, original_len,
        if prepared.is_ok() { size } else { original_len }, started, streamed);
    if let Err(error) = &prepared {
        crate::debug_log::log(|| format!("audio_prepare temporary file failed kind={:?}", error.kind()));
    }
    prepared.map_or(PreparedAudio::Original, PreparedAudio::Trimmed)
}

fn log_audio_preparation(outcome: &str, original: usize, upload: usize, started: Instant, streamed: bool) {
    crate::debug_log::log(|| format!(
        "audio_prepare outcome={outcome} original_bytes={original} upload_bytes={upload} saved_bytes={} processing_ms={:.3} streamed={}",
        original.saturating_sub(upload), started.elapsed().as_secs_f64() * 1000.0, u8::from(streamed)));
    // Same thread as the trim decision; numbers only, no audio or text.
    let voice = unsafe { std::ffi::CStr::from_ptr(gv_audio_report()) }.to_string_lossy().into_owned();
    if !voice.is_empty() { crate::debug_log::log(|| format!("audio_voice {voice}")); }
}

fn chunk_error(stage: &str, error: impl std::fmt::Display) -> String {
    crate::debug_log::log(|| format!("transcription file failed stage={stage} error={error}"));
    error.to_string()
}

pub fn transcribe(
    wav: &Path,
    upload: Option<UploadStream>,
    settings: &Settings,
    cancelled: &AtomicBool,
) -> Result<String, String> {
    if cancelled.load(Ordering::Relaxed) { return Ok(String::new()); }
    let prepared = prepare_audio(wav, settings.transcription_engine != crate::settings::Engine::System, upload);
    if cancelled.load(Ordering::Relaxed) { return Ok(String::new()); }
    let wav = match &prepared {
        PreparedAudio::NoSpeech => return Ok(String::new()),
        PreparedAudio::Trimmed(file) => file.0.as_path(),
        PreparedAudio::Original => wav,
    };
    if settings.transcription_engine == crate::settings::Engine::System {
        return crate::system_speech::transcribe(wav, &settings.language, cancelled)
            .map(|text| clean_text(&text));
    }
    if settings.api_key.is_empty() {
        crate::debug_log::log(|| "transcription blocked reason=missing_api_key".into());
        return Err("API 키를 설정해 주세요".into());
    }
    if settings.provider() != Provider::from_api_key(&settings.api_key) {
        crate::debug_log::log(|| "transcription blocked reason=provider_mismatch".into());
        return Err("선택한 엔진의 API 키를 입력해 주세요".into());
    }
    if settings.provider().is_some_and(Provider::openai_compatible)
        && std::fs::metadata(wav).map_err(|e| chunk_error("metadata", e))?.len() > 24 * 1024 * 1024
    {
        let mut reader = hound::WavReader::open(wav).map_err(|e| chunk_error("open", e))?;
        let spec = reader.spec();
        let frames_per_chunk = u64::from(spec.sample_rate) * 9 * 60;
        let samples_per_chunk = frames_per_chunk * u64::from(spec.channels);
        let mut samples = reader.samples::<i16>();
        let mut result = Vec::new();
        for index in 0.. {
            if cancelled.load(Ordering::Relaxed) {
                return Ok(String::new());
            }
            let path = std::env::temp_dir().join(format!(
                "givoice-{}-{}-{index}-part.wav",
                std::process::id(),
                std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map_err(|e| chunk_error("clock", e))?
                    .as_nanos()
            ));
            let temporary = TemporaryChunk(path);
            let mut writer =
                hound::WavWriter::create(&temporary.0, spec).map_err(|e| chunk_error("create", e))?;
            let mut count = 0u64;
            while count < samples_per_chunk {
                match samples.next() {
                    Some(Ok(sample)) => writer.write_sample(sample).map_err(|e| chunk_error("write", e))?,
                    Some(Err(error)) => return Err(chunk_error("read", error)),
                    None => break,
                }
                count += 1;
            }
            writer.finalize().map_err(|e| chunk_error("finalize", e))?;
            if count == 0 {
                break;
            }
            if cancelled.load(Ordering::Relaxed) {
                return Ok(String::new());
            }
            let text = transcribe_single(&temporary.0, settings, cancelled)?;
            if !text.is_empty() {
                result.push(text);
            }
            if count < samples_per_chunk {
                break;
            }
        }
        return Ok(result.join(" "));
    }
    if cancelled.load(Ordering::Relaxed) {
        return Ok(String::new());
    }
    transcribe_single(wav, settings, cancelled)
}

#[test]
pub(crate) fn response_failure_never_includes_body() {
    assert_eq!(response_text(b"private content").unwrap_err(), "invalid_json");
    assert_eq!(response_text(br#"{"other":"private content"}"#).unwrap_err(), "missing_text");
    assert_eq!(response_text(br#"{"text":"ok"}"#).unwrap(), "ok");
}

fn response_text(response: &[u8]) -> Result<String, &'static str> {
    let result = serde_json::from_slice::<Value>(response).map_err(|_| "invalid_json")
        .and_then(|json| json.get("text").and_then(Value::as_str).map(clean_text).ok_or("missing_text"));
    if let Err(reason) = &result {
        crate::debug_log::log(|| format!("transcription response failed reason={reason}"));
    }
    result
}

fn transcribe_single(
    wav: &Path,
    settings: &Settings,
    cancelled: &AtomicBool,
) -> Result<String, String> {
    let provider = settings.provider().ok_or_else(|| {
        crate::debug_log::log(|| "transcription blocked reason=invalid_provider".into());
        "API 키 형식을 확인해 주세요"
    })?;
    let (host, path) = match provider {
        Provider::OpenAi => ("api.openai.com", "/v1/audio/transcriptions"),
        Provider::ElevenLabs => ("api.elevenlabs.io", "/v1/speech-to-text"),
        Provider::Groq => ("api.groq.com", "/openai/v1/audio/transcriptions"),
    };
    let boundary = format!("Givoice-{}", std::process::id());
    let format = if wav.extension().is_some_and(|extension| extension == "webm") { "webm" } else { "wav" };
    let (prefix, suffix) = multipart(settings, provider, &boundary, format);
    let content_type = format!("multipart/form-data; boundary={boundary}");
    let mut last_error = String::new();
    for attempt in 0..2 {
        if cancelled.load(Ordering::Relaxed) {
            return Ok(String::new());
        }
        crate::debug_log::log(|| {
            format!(
                "transcription request provider={} attempt={}",
                match provider {
                    Provider::OpenAi => "openai",
                    Provider::ElevenLabs => "elevenlabs",
                    Provider::Groq => "groq",
                },
                attempt + 1
            )
        });
        match request(
            host,
            path,
            "POST",
            Some(&settings.api_key),
            provider.openai_compatible(),
            Body::File {
                prefix: &prefix,
                path: wav,
                suffix: &suffix,
            },
            Some(&content_type),
        ) {
            Ok((status, response)) if (200..300).contains(&status) => {
                crate::debug_log::log(|| {
                    format!("transcription HTTP {status} attempt={}", attempt + 1)
                });
                match response_text(&response) {
                    Ok(cleaned) => {
                        if provider.openai_compatible() && is_prompt_echo(&cleaned, &settings.keyterms) {
                            crate::debug_log::log(|| "transcription filtered reason=prompt_echo".into());
                            return Ok(String::new());
                        }
                        return Ok(cleaned);
                    }
                    Err(reason) => {
                        last_error = if reason == "missing_text" {
                            "전사 응답에 텍스트가 없습니다"
                        } else {
                            "전사 응답을 읽을 수 없습니다"
                        }.into();
                    }
                }
            }
            Ok((status, response)) => {
                crate::debug_log::log(|| {
                    format!("transcription HTTP {status} attempt={}", attempt + 1)
                });
                let detail = String::from_utf8_lossy(&response);
                last_error = format!(
                    "전사 실패 (HTTP {status}): {}",
                    detail.chars().take(300).collect::<String>()
                );
                if status != 408 && status != 429 && !(500..600).contains(&status) {
                    break;
                }
            }
            Err(error) => {
                crate::debug_log::log(|| {
                    format!(
                        "transcription transport failure attempt={} local_error={error}",
                        attempt + 1
                    )
                });
                last_error = error;
            }
        }
        if attempt == 0 {
            if cancelled.load(Ordering::Relaxed) {
                return Ok(String::new());
            }
            crate::debug_log::log(|| "transcription retry scheduled after 1s".into());
            std::thread::sleep(Duration::from_secs(1));
        }
    }
    Err(last_error)
}

pub fn models(settings: &Settings) -> Result<Vec<String>, String> {
    let provider = settings.provider().ok_or("API 키 형식을 확인해 주세요")?;
    if Provider::from_api_key(&settings.api_key) != Some(provider) {
        return Err("선택한 엔진의 API 키를 입력해 주세요".into());
    }
    let (host, path) = match provider {
        Provider::OpenAi => ("api.openai.com", "/v1/models"),
        Provider::ElevenLabs => ("api.elevenlabs.io", "/openapi.json"),
        Provider::Groq => ("api.groq.com", "/openai/v1/models"),
    };
    let (status, response) = request(
        host,
        path,
        "GET",
        provider.openai_compatible().then_some(settings.api_key.as_str()),
        provider.openai_compatible(),
        Body::Empty,
        None,
    )?;
    if !(200..300).contains(&status) {
        return Err(format!("모델 목록 요청 실패 (HTTP {status})"));
    }
    let json: Value = serde_json::from_slice(&response).map_err(|e| e.to_string())?;
    if provider == Provider::ElevenLabs {
        return scribe_catalog(&json);
    }
    let items = json.get("data").and_then(Value::as_array)
        .ok_or("모델 목록을 읽을 수 없습니다")?;
    let mut result: Vec<String> = items
        .iter()
        .filter_map(|item| item.get("id").and_then(Value::as_str))
        .filter(|name| {
            let supported = match provider {
                Provider::OpenAi => name.contains("transcribe") || *name == "whisper-1",
                Provider::ElevenLabs => unreachable!(),
                Provider::Groq => name.starts_with("whisper-"),
            };
            supported && !has_date_suffix(name)
        })
        .map(str::to_owned)
        .collect();
    result.sort();
    result.dedup();
    Ok(result)
}

pub const SCRIBE_MODELS: &[&str] = &["scribe_v3", "scribe_v2", "scribe_v2_medical", "scribe_v1"];

fn scribe_catalog(spec: &Value) -> Result<Vec<String>, String> {
    let schema = &spec["paths"]["/v1/speech-to-text"]["post"]["requestBody"]["content"]
        ["multipart/form-data"]["schema"];
    let upload = schema["$ref"].as_str()
        .and_then(|r| r.strip_prefix("#/components/schemas/"))
        .map(|name| &spec["components"]["schemas"][name])
        .unwrap_or(schema);
    let model = &upload["properties"]["model_id"];
    let mut ids: Vec<String> = ["enum", "examples"].iter()
        .filter_map(|field| model[*field].as_array())
        .flatten()
        .filter_map(Value::as_str)
        .filter(|id| id.starts_with("scribe_") && id.len() > 7
            && id.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
            && !id.ends_with("_live") && !id.contains("realtime"))
        .map(str::to_owned).collect();
    if ids.is_empty() {
        return Err("ElevenLabs 공개 명세에서 전사 모델을 찾지 못했습니다".into());
    }
    ids.extend(SCRIBE_MODELS.iter().map(|s| s.to_string()));
    ids.sort();
    ids.dedup();
    Ok(ids)
}

fn has_date_suffix(name: &str) -> bool {
    let Some(suffix) = name.get(name.len().saturating_sub(11)..) else {
        return false;
    };
    let bytes = suffix.as_bytes();
    bytes.len() == 11
        && bytes[0] == b'-'
        && bytes[5] == b'-'
        && bytes[8] == b'-'
        && bytes
            .iter()
            .enumerate()
            .all(|(i, c)| [0, 5, 8].contains(&i) || c.is_ascii_digit())
}

pub(crate) fn clean_text(text: &str) -> String {
    let mut result = String::new();
    let mut remaining = text;
    while let Some(start) = remaining.find('[') {
        result.push_str(&remaining[..start]);
        let after_open = &remaining[start + 1..];
        if let Some(end) = after_open.find(']') {
            remaining = &after_open[end + 1..];
        } else {
            remaining = &remaining[start..];
            break;
        }
    }
    result.push_str(remaining);
    result.split_whitespace().collect::<Vec<_>>().join(" ")
}

fn is_prompt_echo(text: &str, keyterms: &[String]) -> bool {
    if keyterms.is_empty() {
        return false;
    }
    let terms = keyterms.join(", ");
    let candidate = text.trim().trim_end_matches(['.', '。', '!', ' ']);
    candidate == format!("이 녹음에는 다음 용어가 포함됩니다: {terms}")
        || candidate == format!("고유명사 표기 참고: {terms}")
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn public_upload_models_keep_known_scribe_versions() {
        let mut spec = serde_json::json!({});
        spec["paths"]["/v1/speech-to-text"]["post"]["requestBody"]["content"]
            ["multipart/form-data"]["schema"]["$ref"] = "#/components/schemas/Upload".into();
        spec["components"]["schemas"]["Upload"]["properties"]["model_id"] = serde_json::json!({
            "examples": ["scribe_v4", "scribe_v4_live", "scribe_v4_realtime", "eleven_v3"],
            "enum": ["scribe_v4", "scribe_v5"]
        });
        assert_eq!(scribe_catalog(&spec).unwrap(),
            ["scribe_v1", "scribe_v2", "scribe_v2_medical", "scribe_v3", "scribe_v4", "scribe_v5"]);
        assert!(scribe_catalog(&Value::Null).is_err());
    }

    #[test]
    fn system_engine_checks_language_before_requesting_api_credentials_or_audio() {
        let mut settings = Settings::default();
        settings.transcription_engine = crate::settings::Engine::System;
        settings.language = "not-a-language".into();
        let error = transcribe(
            Path::new("missing-fixture.wav"),
            None,
            &settings,
            &AtomicBool::new(false),
        )
        .unwrap_err();
        assert!(error.contains("not-a-language"));
        assert!(!error.contains("API 키"));
    }

    #[test]
    fn explicit_provider_rejects_another_services_key_before_network_access() {
        let mut settings = Settings::default();
        settings.transcription_engine = crate::settings::Engine::OpenAi;
        settings.api_key = "gsk_fixture".into();
        let error = transcribe(
            Path::new("missing-fixture.wav"),
            None,
            &settings,
            &AtomicBool::new(false),
        )
        .unwrap_err();
        assert!(error.contains("선택한 엔진"));
        assert!(models(&settings).unwrap_err().contains("선택한 엔진"));
    }
    #[test]
    fn cleans_transcript() {
        assert_eq!(clean_text("안녕 [noise]  하세요"), "안녕 하세요");
        assert_eq!(clean_text("안녕 [unfinished"), "안녕 [unfinished");
    }
    #[test]
    fn detects_dated_model() {
        assert!(has_date_suffix("gpt-transcribe-2025-01-01"));
        assert!(!has_date_suffix("gpt-transcribe"));
    }
    #[test]
    fn multipart_uses_only_the_active_provider_fields() {
        let mut settings = Settings::default();
        settings.api_key = "sk-openai-example".into();
        settings.keyterms = vec!["Givoice".into()];
        let (openai, suffix) = multipart(&settings, Provider::OpenAi, "boundary", "webm");
        let openai = String::from_utf8(openai).unwrap();
        assert!(openai.contains("name=\"model\"\r\n\r\ngpt-transcribe"));
        assert!(openai.contains("name=\"prompt\""));
        assert!(openai.contains("고유명사 표기 참고: Givoice"));
        assert!(!openai.contains("이 녹음에는 다음 용어가 포함됩니다"));
        assert!(!openai.contains("name=\"model_id\""));
        assert_eq!(suffix, b"\r\n--boundary--\r\n");

        settings.api_key = "sk_elevenlabs_example".into();
        let (elevenlabs, _) = multipart(&settings, Provider::ElevenLabs, "boundary", "webm");
        let elevenlabs = String::from_utf8(elevenlabs).unwrap();
        assert!(elevenlabs.contains("name=\"model_id\"\r\n\r\nscribe_v3"));
        assert!(elevenlabs.contains("name=\"no_verbatim\""));
        assert!(!elevenlabs.contains("name=\"prompt\""));

        let (groq, _) = multipart(&settings, Provider::Groq, "boundary", "webm");
        let groq = String::from_utf8(groq).unwrap();
        assert!(groq.contains("name=\"model\"\r\n\r\nwhisper-large-v3-turbo"));
        assert!(groq.contains("name=\"prompt\""));
        assert!(!groq.contains("name=\"model_id\""));
    }

    #[test]
    fn discards_prompt_echo_without_discarding_spoken_terms() {
        let terms = vec!["비디오스튜".into(), "후잉".into()];
        assert!(is_prompt_echo(
            "이 녹음에는 다음 용어가 포함됩니다: 비디오스튜, 후잉.",
            &terms
        ));
        assert!(is_prompt_echo(
            "고유명사 표기 참고: 비디오스튜, 후잉",
            &terms
        ));
        assert!(!is_prompt_echo("비디오스튜와 후잉을 사용합니다", &terms));
    }
}
