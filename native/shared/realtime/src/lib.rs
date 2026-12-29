#[cfg(feature = "givoice-updater")]
pub use givoice_updater::{givoice_launch_update, givoice_update_start};

use base64::{engine::general_purpose::STANDARD, Engine};
use serde_json::{json, Value};
use std::{
    io::ErrorKind,
    net::{TcpStream, ToSocketAddrs},
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc, Mutex,
    },
    time::{Duration, Instant},
};
use tungstenite::{client::IntoClientRequest, Message};

#[cfg(target_os = "linux")]
mod ffi;
#[cfg(test)]
mod tests;

pub const OPENAI: &str = "gpt-live-transcribe";
pub const SCRIBE: [&str; 2] = ["scribe_v3_live", "scribe_v2_realtime"];

/// An append-only editor cannot revise old words. Recover the next boundary
/// only if the last spoken word still occurs unambiguously in the revision.
/// Callers must hold Enter whenever this path is used.
pub fn continuation<'a>(written: &str, next: &'a str) -> Option<&'a str> {
    let word = written
        .split_whitespace()
        .next_back()?
        .trim_end_matches(['.', ',', '!', '?', '。', '！', '？']);
    if word.is_empty() || next.contains('[') {
        return None;
    }
    let mut offset = None;
    for token in next.split_whitespace() {
        if token.trim_end_matches(['.', ',', '!', '?', '。', '！', '？']) == word {
            if offset.is_some() {
                return None;
            }
            offset = Some(token.as_ptr() as usize - next.as_ptr() as usize + token.len());
        }
    }
    next.get(offset?..)
}

// Scribe manual commits bound the amount of revisable text on long turns.
// Prefer a quiet 100 ms packet after 20 s, with a hard boundary at 24 s.
#[derive(Default)]
struct Segments {
    bytes: usize,
    pending: usize,
}

impl Segments {
    fn checkpoint(&mut self, pcm: &[u8]) -> bool {
        self.bytes += pcm.len();
        if self.bytes < 20 * 32000 {
            return false;
        }
        if self.bytes < 24 * 32000
            && pcm
                .chunks_exact(2)
                .any(|s| i16::from_le_bytes([s[0], s[1]]).unsigned_abs() > 512)
        {
            return false;
        }
        self.bytes = 0;
        self.pending += 1;
        true
    }

    fn final_reply(&mut self, ended: bool) -> bool {
        if self.pending == 0 {
            self.bytes = 0;
            return ended;
        }
        self.pending -= 1;
        false
    }
}

#[derive(Default)]
struct Buffers {
    audio: Vec<u8>,
    partial: Option<String>,
    result: Option<Result<String, ()>>,
    end: bool,
}

#[derive(Clone, Default)]
pub struct Input {
    buffers: Arc<Mutex<Buffers>>,
    cancelled: Arc<AtomicBool>,
}
impl Input {
    pub fn push(&self, pcm: &[u8]) {
        let mut b = self.buffers.lock().unwrap();
        if b.end || b.result.is_some() {
            return;
        }
        if b.audio.len() + pcm.len() > 480_000 {
            self.cancelled.store(true, Ordering::Release);
            return;
        }
        b.audio.extend_from_slice(pcm);
    }
}

pub struct Live(Input);
impl Drop for Live {
    fn drop(&mut self) {
        self.0.cancelled.store(true, Ordering::Release);
    }
}

impl Live {
    pub fn start(model: &str, key: &str, language: &str) -> Self {
        let input = Input::default();
        let worker = input.clone();
        let (model, key, language) = (model.to_owned(), key.to_owned(), language.to_owned());
        std::thread::spawn(move || {
            let result = run(&worker, &model, &key, &language);
            worker.buffers.lock().unwrap().result = Some(result);
        });
        Self(input)
    }
    pub fn input(&self) -> Input {
        self.0.clone()
    }
    pub fn partial(&self) -> Option<String> {
        self.0.buffers.lock().unwrap().partial.take()
    }
    pub fn failed(&self) -> bool {
        matches!(self.0.buffers.lock().unwrap().result, Some(Err(())))
    }
    pub fn finish(&self, cancelled: impl Fn() -> bool) -> Result<String, ()> {
        self.0.buffers.lock().unwrap().end = true;
        let start = Instant::now();
        while !cancelled() && start.elapsed() < Duration::from_secs(25) {
            if let Some(result) = self.0.buffers.lock().unwrap().result.take() {
                return result;
            }
            std::thread::sleep(Duration::from_millis(20));
        }
        self.0.cancelled.store(true, Ordering::Release);
        Err(())
    }
}

fn packet(pcm: &[u8], openai: bool, last: bool) -> Value {
    if !openai {
        return json!({"message_type":"input_audio_chunk","audio_base_64":STANDARD.encode(pcm),
            "sample_rate":16000,"commit":last});
    }
    let mut out = Vec::with_capacity(pcm.len() * 3 / 2);
    for pair in pcm.chunks_exact(4) {
        let a = i16::from_le_bytes([pair[0], pair[1]]);
        let b = i16::from_le_bytes([pair[2], pair[3]]);
        for x in [a, ((i32::from(a) + i32::from(b)) / 2) as i16, b] {
            out.extend_from_slice(&x.to_le_bytes());
        }
    }
    if pcm.len() % 4 == 2 {
        out.extend_from_slice(&pcm[pcm.len() - 2..]);
    }
    json!({"type":"input_audio_buffer.append","audio":STANDARD.encode(out)})
}

fn setup() -> Value {
    json!({"type":"session.update","session":{"type":"transcription","audio":{"input":{
        "format":{"type":"audio/pcm","rate":24000},"turn_detection":null,
        "transcription":{"model":OPENAI}
    }}}})
}

fn run(input: &Input, model: &str, key: &str, language: &str) -> Result<String, ()> {
    let openai = model == OPENAI;
    let (host, url, header, value) = if openai && key.starts_with("sk-") {
        (
            "api.openai.com",
            "wss://api.openai.com/v1/realtime?intent=transcription".to_owned(),
            "authorization",
            format!("Bearer {key}"),
        )
    } else if SCRIBE.contains(&model) && key.starts_with("sk_") {
        let mut url = format!("wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id={model}&audio_format=pcm_16000&commit_strategy=manual");
        if (2..=3).contains(&language.len()) && language.bytes().all(|b| b.is_ascii_alphabetic()) {
            url.push_str("&language_code=");
            url.push_str(language);
        }
        ("api.elevenlabs.io", url, "xi-api-key", key.to_owned())
    } else {
        return Err(());
    };
    let mut req = url.into_client_request().map_err(|_| ())?;
    req.headers_mut()
        .insert(header, value.parse().map_err(|_| ())?);
    let tcp = (host, 443)
        .to_socket_addrs()
        .map_err(|_| ())?
        .find_map(|addr| TcpStream::connect_timeout(&addr, Duration::from_secs(5)).ok())
        .ok_or(())?;
    tcp.set_read_timeout(Some(Duration::from_secs(10)))
        .map_err(|_| ())?;
    tcp.set_write_timeout(Some(Duration::from_secs(8)))
        .map_err(|_| ())?;
    if input.cancelled.load(Ordering::Acquire) {
        return Err(());
    }
    let control = tcp.try_clone().map_err(|_| ())?;
    let (mut ws, _) = tungstenite::client_tls(req, tcp).map_err(|_| ())?;
    control
        .set_read_timeout(Some(Duration::from_millis(25)))
        .map_err(|_| ())?;
    if openai {
        ws.send(Message::text(setup().to_string()))
            .map_err(|_| ())?;
    }
    pump(input, openai, &mut ws)
}

fn pump<S: std::io::Read + std::io::Write>(
    input: &Input,
    openai: bool,
    ws: &mut tungstenite::WebSocket<S>,
) -> Result<String, ()> {
    let mut ready = false;
    let mut committed = false;
    let mut segments = Segments::default();
    let mut delta = String::new();
    let mut stable = String::new();
    let start = Instant::now();
    while !input.cancelled.load(Ordering::Acquire) {
        if !ready && start.elapsed() > Duration::from_secs(12) {
            return Err(());
        }
        if ready && !committed {
            let (bytes, end) = {
                let mut b = input.buffers.lock().unwrap();
                let count = if b.end {
                    b.audio.len()
                } else {
                    b.audio.len().saturating_sub(1) / 3200 * 3200
                };
                (b.audio.drain(..count).collect::<Vec<_>>(), b.end)
            };
            let mut chunks = bytes.chunks(3200).peekable();
            while let Some(chunk) = chunks.next() {
                if input.cancelled.load(Ordering::Acquire) {
                    return Err(());
                }
                let checkpoint = !openai && !end && segments.checkpoint(chunk);
                let packet = packet(
                    chunk,
                    openai,
                    checkpoint || (end && chunks.peek().is_none()),
                );
                ws.send(Message::text(packet.to_string())).map_err(|_| ())?;
            }
            if end {
                if openai {
                    ws.send(Message::text(r#"{"type":"input_audio_buffer.commit"}"#))
                        .map_err(|_| ())?;
                }
                committed = true;
            }
        }
        let message = match ws.read() {
            Ok(Message::Text(text)) => text,
            Ok(Message::Close(_)) => return Err(()),
            Ok(_) => continue,
            Err(tungstenite::Error::Io(e))
                if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut) =>
            {
                continue
            }
            Err(_) => return Err(()),
        };
        let event: Value = serde_json::from_str(&message).map_err(|_| ())?;
        let kind = event[if openai { "type" } else { "message_type" }]
            .as_str()
            .ok_or(())?;
        if event.get("error").is_some_and(|v| !v.is_null())
            || kind.contains("error")
            || kind.ends_with(".failed")
        {
            return Err(());
        }
        let text = match kind {
            "session.updated" | "transcription_session.updated" | "session_started" => {
                ready = true;
                continue;
            }
            "conversation.item.input_audio_transcription.delta" => {
                delta.push_str(event["delta"].as_str().ok_or(())?);
                delta.clone()
            }
            "partial_transcript" => {
                let value = event["text"].as_str().ok_or(())?.trim_start();
                if value.is_empty() {
                    continue;
                }
                stable.clone() + value
            }
            "committed_transcript" | "conversation.item.input_audio_transcription.completed" => {
                stable.push_str(
                    event[if openai { "transcript" } else { "text" }]
                        .as_str()
                        .ok_or(())?
                        .trim(),
                );
                if segments.final_reply(committed) {
                    let _ = ws.close(None);
                    return Ok(stable.trim_end().to_owned());
                }
                if !stable.is_empty() && !stable.ends_with(' ') {
                    stable.push(' ');
                }
                delta.clone_from(&stable);
                stable.clone()
            }
            _ => continue,
        };
        input.buffers.lock().unwrap().partial = Some(text);
    }
    Err(())
}
