//! Streams microphone audio to a realtime STT service while recording.
//! `partial` is the revisable text to show on screen; `confirmed` only ever
//! grows, so a client can append its new tail to the target editor.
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
mod caption;
pub use caption::Caption;
#[cfg(test)]
mod tests;

pub const OPENAI: &str = "gpt-live-transcribe";
pub const SCRIBE: [&str; 2] = ["scribe_v3_live", "scribe_v2_realtime"];

/// Silence that ends a segment and lets it be typed into the editor.
const PAUSE_SECONDS: &str = "1.0";
/// 100 ms of 16 kHz mono PCM16.
const PACKET: usize = 3200;
const PAUSE_PACKETS: u32 = 10;
/// Dots disappear after this much quiet without any recognized text.
const LISTEN_PACKETS: u32 = 20;
/// How long to wait for further replies after the last Scribe commit. A VAD
/// commit already in flight can answer just before the final one.
const SETTLE: Duration = Duration::from_millis(500);

#[derive(Default)]
struct Buffers {
    speech: Vec<u8>,
    audio: Vec<u8>,
    voice: Voice,
    /// Audio not yet long enough to judge as one packet.
    heard: Vec<u8>,
    /// Transcript so far, whether part of it is still interim, and what
    /// `partial` last returned.
    text: String,
    pending: bool,
    shown: String,
    confirmed: Option<String>,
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
        // 30 s of backlog means the connection cannot keep up.
        if b.audio.len() + pcm.len() > 960_000 {
            self.cancelled.store(true, Ordering::Release);
            return;
        }
        b.audio.extend_from_slice(pcm);
        b.heard.extend_from_slice(pcm);
        while b.heard.len() >= PACKET {
            let packet: Vec<u8> = b.heard.drain(..PACKET).collect();
            b.voice.feed(&packet);
        }
    }
}

pub struct Live(Input);
impl Drop for Live {
    fn drop(&mut self) {
        self.0.cancelled.store(true, Ordering::Release);
    }
}

pub struct Config {
    pub model: String,
    pub key: String,
    pub language: String,
    /// Newline-separated recognition words.
    pub keyterms: String,
    /// Ask ElevenLabs to leave out filler words.
    pub no_verbatim: bool,
}

impl Live {
    pub fn start(config: Config) -> Self {
        let input = Input::default();
        let worker = input.clone();
        std::thread::spawn(move || {
            let result = run(&worker, &config);
            worker.buffers.lock().unwrap().result = Some(result);
        });
        Self(input)
    }
    pub fn input(&self) -> Input {
        self.0.clone()
    }
    pub fn confirmed(&self) -> Option<String> {
        self.0.buffers.lock().unwrap().confirmed.take()
    }
    /// The text to show, when it changed. Trailing dots mean speech is being
    /// heard that has no text yet.
    pub fn partial(&self) -> Option<String> {
        let mut b = self.0.buffers.lock().unwrap();
        let mut text = b.text.clone();
        if !b.pending && b.voice.listening() {
            join(&mut text, "...");
        }
        (text != b.shown).then(|| {
            b.shown.clone_from(&text);
            text
        })
    }
    pub fn failed(&self) -> bool {
        matches!(self.0.buffers.lock().unwrap().result, Some(Err(())))
    }
    pub fn finish(&self, cancelled: impl Fn() -> bool) -> Result<String, ()> {
        self.finish_with_speech(Vec::new(), cancelled)
    }
    pub fn finish_with_speech(&self, speech: Vec<u8>, cancelled: impl Fn() -> bool) -> Result<String, ()> {
        {
            let mut b = self.0.buffers.lock().unwrap();
            b.speech = speech;
            b.end = true;
        }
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

fn join(to: &mut String, text: &str) {
    let text = text.trim();
    if text.is_empty() {
        return;
    }
    if !to.is_empty() {
        to.push(' ');
    }
    to.push_str(text);
}

fn letters(text: &str) -> String {
    text.chars().filter(|c| c.is_alphanumeric()).collect()
}

/// Tells speech from the room's noise. It drives OpenAI's segment commits (the
/// live model has no server VAD) and rejects text recognized out of silence.
#[derive(Default)]
struct Voice {
    /// Level of the room without speech; follows quiet packets down at once.
    floor: f64,
    loud_run: u32,
    quiet: u32,
    /// Speech since the last commit.
    fresh: bool,
    bytes: usize,
}

impl Voice {
    fn feed(&mut self, pcm: &[u8]) {
        let samples = pcm.len() / 2;
        if samples == 0 {
            return;
        }
        let sum: f64 = pcm
            .chunks_exact(2)
            .map(|s| f64::from(i16::from_le_bytes([s[0], s[1]])).powi(2))
            .sum();
        let level = (sum / samples as f64).sqrt();
        // Rises by 0.5% a packet, so a noisier room is learned within a minute.
        self.floor = if self.bytes == 0 && self.floor == 0.0 {
            level
        } else {
            level.min(self.floor.max(20.0) * 1.005)
        };
        self.bytes += pcm.len();
        if level > (self.floor * 2.0).max(150.0) {
            self.loud_run += 1;
            // A single loud packet is a click, not a word.
            if self.loud_run >= 2 {
                self.quiet = 0;
                self.fresh = true;
            }
        } else {
            self.loud_run = 0;
            self.quiet += 1;
        }
    }
    fn paused(&self) -> bool {
        self.fresh && self.quiet >= PAUSE_PACKETS
    }
    fn listening(&self) -> bool {
        self.fresh && self.quiet < LISTEN_PACKETS
    }
    /// A segment ended. Speech that has already resumed stays pending.
    fn committed(&mut self) {
        if self.quiet >= PAUSE_PACKETS * 4 / 5 {
            self.fresh = false;
        }
        self.bytes = 0;
    }
}

#[derive(Default)]
struct Item {
    id: String,
    delta: String,
    done: Option<String>,
}

/// Turns service events into the stable and revisable transcript.
#[derive(Default)]
struct Transcript {
    stable: String,
    /// Scribe: interim text of the segment being spoken.
    interim: String,
    /// OpenAI: turns in commit order; completions can arrive out of order.
    items: Vec<Item>,
    settled: usize,
    /// Letters of the Scribe segment just committed, until new speech shows up.
    echo: String,
}

impl Transcript {
    /// Scribe re-sends the last words of a committed segment as new interim
    /// text; showing them would repeat what was already typed.
    fn hear(&mut self, partial: &str) {
        let heard = letters(partial);
        let tail = self
            .echo
            .chars()
            .count()
            .saturating_sub(heard.chars().count() + 6);
        let tail: String = self.echo.chars().skip(tail).collect();
        let shown = letters(&self.interim).chars().count();
        // Long segments alternate with cut-off guesses; keep the fuller one.
        if heard.chars().count() + 6 < shown {
            return;
        }
        self.interim.clear();
        if !heard.is_empty() && !tail.contains(&heard) {
            self.echo.clear();
            self.interim = partial.trim().to_owned();
        }
    }
    fn item(&mut self, id: &str) -> &mut Item {
        let at = self.items.iter().position(|i| i.id == id).unwrap_or_else(|| {
            self.items.push(Item {
                id: id.to_owned(),
                ..Item::default()
            });
            self.items.len() - 1
        });
        &mut self.items[at]
    }
    /// Moves finished turns into the stable text. True when it grew.
    fn settle(&mut self) -> bool {
        let before = self.stable.len();
        while let Some(done) = self.items.get(self.settled).and_then(|i| i.done.as_deref()) {
            join(&mut self.stable, done);
            self.settled += 1;
        }
        self.stable.len() != before
    }
    fn pending(&self) -> bool {
        !self.interim.is_empty()
            || self.items[self.settled..]
                .iter()
                .any(|i| i.done.is_some() || !i.delta.is_empty())
    }
    fn display(&self) -> String {
        let mut text = self.stable.clone();
        for item in &self.items[self.settled..] {
            join(&mut text, item.done.as_deref().unwrap_or(&item.delta));
        }
        join(&mut text, &self.interim);
        text
    }
}

fn packet(pcm: &[u8], openai: bool, last: bool) -> Value {
    if !openai {
        return json!({"message_type":"input_audio_chunk","audio_base_64":STANDARD.encode(pcm),
            "sample_rate":16000,"commit":last});
    }
    // OpenAI accepts 24 kHz only: two input samples become three.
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

fn words(keyterms: &str) -> impl Iterator<Item = &str> {
    keyterms
        .lines()
        .map(str::trim)
        .filter(|w| !w.is_empty() && !w.contains(['<', '>']))
}

fn language(code: &str) -> Option<&str> {
    ((2..=3).contains(&code.len()) && code.bytes().all(|b| b.is_ascii_alphabetic())).then_some(code)
}

fn setup(config: &Config) -> Value {
    let mut transcription = json!({"model":OPENAI});
    if let Some(code) = language(&config.language) {
        transcription["languages"] = json!([code]);
    }
    let keywords: Vec<&str> = words(&config.keyterms).collect();
    if !keywords.is_empty() {
        transcription["keywords"] = json!(keywords);
    }
    json!({"type":"session.update","session":{"type":"transcription","audio":{"input":{
        "format":{"type":"audio/pcm","rate":24000},"turn_detection":null,
        "transcription":transcription
    }}}})
}

fn encode(text: &str) -> String {
    text.bytes()
        .map(|b| {
            if b.is_ascii_alphanumeric() || b"-._~".contains(&b) {
                char::from(b).to_string()
            } else {
                format!("%{b:02X}")
            }
        })
        .collect()
}

fn scribe_url(config: &Config) -> String {
    let mut url = format!(
        "wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id={}&audio_format=pcm_16000\
         &commit_strategy=vad&vad_silence_threshold_secs={PAUSE_SECONDS}&include_timestamps=true",
        config.model
    );
    if config.no_verbatim {
        url.push_str("&no_verbatim=true");
    }
    if let Some(code) = language(&config.language) {
        url.push_str("&language_code=");
        url.push_str(code);
    }
    // Realtime limits: 100 terms and 1000 characters in total.
    let mut total = 0;
    for word in words(&config.keyterms).take(100) {
        total += word.chars().count();
        if total > 1000 {
            break;
        }
        url.push_str("&keyterms=");
        url.push_str(&encode(word));
    }
    url
}

fn run(input: &Input, config: &Config) -> Result<String, ()> {
    let openai = config.model == OPENAI;
    let key = &config.key;
    let (host, url, header, value) = if openai && key.starts_with("sk-") {
        (
            "api.openai.com",
            "wss://api.openai.com/v1/realtime?intent=transcription".to_owned(),
            "authorization",
            format!("Bearer {key}"),
        )
    } else if SCRIBE.contains(&config.model.as_str()) && key.starts_with("sk_") {
        (
            "api.elevenlabs.io",
            scribe_url(config),
            "xi-api-key",
            key.to_owned(),
        )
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
    let (mut ws, _) = tungstenite::client_tls(req, tcp).map_err(|_| ())?;
    // Set on the socket in use: on Windows a timeout set on a cloned handle
    // does not reach it, and each read would stall sending for 10 s.
    let tungstenite::stream::MaybeTlsStream::Rustls(tls) = ws.get_ref() else {
        return Err(());
    };
    tls.sock
        .set_read_timeout(Some(Duration::from_millis(25)))
        .map_err(|_| ())?;
    if openai {
        ws.send(Message::text(setup(config).to_string()))
            .map_err(|_| ())?;
    }
    pump(input, openai, &mut ws)
}

// Check the last word of the last Scribe segment on the original PCM timeline.
fn checked_text<'a>(text: &'a str, event: &Value, speech: &[u8]) -> &'a str {
    let Some(words) = event["words"].as_array() else { return text };
    let Some(segment) = event["text"].as_str() else { return text };
    let segment = segment.trim();
    if segment.is_empty() || !text.ends_with(segment) { return text; }
    let tail = segment.split_whitespace().next_back().unwrap();
    let token = letters(tail);
    if token.is_empty() { return text; }
    let before = text[..text.len() - tail.len()].trim_end();
    let Some(word) = words.iter().rev().find(|w| w["type"] == "word") else { return before };
    if word["text"].as_str().map(letters).as_ref() != Some(&token) {
        // A trailing word may be absent from the alignment altogether.
        let aligned: String = words.iter().filter_map(|w| w["text"].as_str()).collect();
        return if letters(&aligned) == letters(&segment[..segment.len() - tail.len()]) { before } else { text };
    }
    let (Some(start), Some(end)) = (word["start"].as_f64(), word["end"].as_f64()) else { return before };
    if start < 0.0 || end <= start { return before; }
    if speech.is_empty() || end * 50.0 > speech.len() as f64 + 1e-8 { return text; }
    let from = (start * 50.0).floor() as usize;
    let to = ((end * 50.0).ceil() as usize).min(speech.len());
    if speech[from..to].contains(&1) { text } else { before }
}

fn pump<S: std::io::Read + std::io::Write>(
    input: &Input,
    openai: bool,
    ws: &mut tungstenite::WebSocket<S>,
) -> Result<String, ()> {
    const COMMIT: &str = r#"{"type":"input_audio_buffer.commit"}"#;
    let mut ready = false;
    let mut ended: Option<Instant> = None;
    // Deadline for more Scribe replies once one has arrived after the end.
    let mut settle: Option<Instant> = None;
    let mut transcript = Transcript::default();
    let mut last_commit = String::new();
    let mut timestamps = Value::Null;
    let mut pause = Voice::default();
    let mut commits = 0;
    let start = Instant::now();
    while !input.cancelled.load(Ordering::Acquire) {
        if !ready && start.elapsed() > Duration::from_secs(12) {
            return Err(());
        }
        if ready && ended.is_none() {
            let (bytes, end) = {
                let mut b = input.buffers.lock().unwrap();
                // Hold one byte back so the final packet is never empty.
                let count = if b.end {
                    b.audio.len()
                } else {
                    b.audio.len().saturating_sub(1) / PACKET * PACKET
                };
                (b.audio.drain(..count).collect::<Vec<_>>(), b.end)
            };
            let mut chunks = bytes.chunks(PACKET).peekable();
            while let Some(chunk) = chunks.next() {
                if input.cancelled.load(Ordering::Acquire) {
                    return Err(());
                }
                let last = end && chunks.peek().is_none();
                ws.send(Message::text(
                    packet(chunk, openai, !openai && last).to_string(),
                ))
                .map_err(|_| ())?;
                if openai {
                    pause.feed(chunk);
                    if pause.paused() {
                        ws.send(Message::text(COMMIT)).map_err(|_| ())?;
                        commits += 1;
                        pause.committed();
                    }
                }
            }
            if end {
                // Committing less than 100 ms, or only silence, is rejected or wasted.
                if openai && (commits == 0 || pause.fresh) && pause.bytes >= PACKET {
                    ws.send(Message::text(COMMIT)).map_err(|_| ())?;
                    commits += 1;
                }
                ended = Some(Instant::now());
            }
        }
        if let Some(since) = ended {
            let complete = if openai {
                transcript.settled >= commits
            } else {
                settle.is_some_and(|at| at.elapsed() >= SETTLE)
                    // Nothing was left to commit after the server's own VAD.
                    || (since.elapsed() >= Duration::from_secs(6) && transcript.interim.is_empty())
            };
            if complete {
                let _ = ws.close(None);
                let b = input.buffers.lock().unwrap();
                return Ok(checked_text(&transcript.stable, &timestamps, &b.speech).to_owned());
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
        let id = event["item_id"].as_str().unwrap_or("");
        let mut grew = false;
        match kind {
            "session.updated" | "transcription_session.updated" | "session_started" => {
                ready = true;
                continue;
            }
            "input_audio_buffer.committed" => {
                transcript.item(id);
                continue;
            }
            "conversation.item.input_audio_transcription.delta" => {
                let delta = event["delta"].as_str().ok_or(())?;
                transcript.item(id).delta.push_str(delta);
            }
            "conversation.item.input_audio_transcription.completed" => {
                let text = event["transcript"].as_str().ok_or(())?.to_owned();
                transcript.item(id).done = Some(text);
                grew = transcript.settle();
            }
            "partial_transcript" => {
                // Require fresh voice activity to start a new partial.
                if !transcript.interim.is_empty() || input.buffers.lock().unwrap().voice.fresh {
                    transcript.hear(event["text"].as_str().ok_or(())?);
                }
                if !transcript.interim.is_empty() {
                    settle = None;
                }
            }
            "committed_transcript" => {
                let before = transcript.stable.len();
                let text = event["text"].as_str().ok_or(())?;
                if !text.trim().is_empty() {
                    timestamps = Value::Null;
                    last_commit = text.to_owned();
                }
                join(&mut transcript.stable, text);
                if !letters(text).is_empty() {
                    transcript.echo = letters(text);
                }
                transcript.interim.clear();
                input.buffers.lock().unwrap().voice.committed();
                grew = transcript.stable.len() != before;
                if ended.is_some() {
                    settle = Some(Instant::now());
                }
            }
            "committed_transcript_with_timestamps" => {
                if event["text"].as_str() == Some(&last_commit) {
                    timestamps = event;
                }
                continue;
            }
            // Scribe reports a commit with too little audio this way; the text
            // already committed is complete.
            "commit_throttled" | "insufficient_audio_activity" if ended.is_some() => {
                settle = Some(Instant::now());
                continue;
            }
            _ => {
                if kind.contains("error")
                    || kind.ends_with(".failed")
                    || event.get("error").is_some_and(|v| !v.is_null())
                {
                    return Err(());
                }
                continue;
            }
        }
        let mut buffers = input.buffers.lock().unwrap();
        // Defer a late commit until its timestamp check or final delivery.
        if !openai && ended.is_some() {
            continue;
        }
        if grew {
            buffers.confirmed = Some(transcript.stable.clone());
        }
        buffers.text = transcript.display();
        buffers.pending = transcript.pending();
    }
    Err(())
}
