use cpal::traits::{DeviceTrait, HostTrait, StreamTrait};
use cpal::{SampleFormat, Stream, StreamConfig};
use crate::transcriber::UploadStream;
use std::{
    fs,
    path::PathBuf,
    sync::{
        mpsc::{self, SyncSender},
        atomic::{AtomicU64, Ordering},
        Arc, Mutex,
    },
    thread::{self, JoinHandle},
};

#[derive(Default)]
struct CaptureStats {
    callbacks: AtomicU64,
    samples: AtomicU64,
    dropped: AtomicU64,
}

impl CaptureStats {
    fn submit(&self, sink: &SyncSender<Vec<i16>>, output: Vec<i16>) {
        self.callbacks.fetch_add(1, Ordering::Relaxed);
        let samples = output.len() as u64;
        self.samples.fetch_add(samples, Ordering::Relaxed);
        if sink.try_send(output).is_err() {
            self.dropped.fetch_add(samples, Ordering::Relaxed);
        }
    }

    fn summary(&self) -> String {
        format!("capture callbacks={} input_frames={} dropped_frames={}",
            self.callbacks.load(Ordering::Relaxed), self.samples.load(Ordering::Relaxed),
            self.dropped.load(Ordering::Relaxed))
    }
}

fn audio_error(stage: &str, error: impl std::fmt::Display) -> String {
    crate::debug_log::log(|| format!("audio failed stage={stage} error={error}"));
    error.to_string()
}

#[derive(Debug, PartialEq)]
pub enum WavFailure { Empty, Unavailable }

pub fn validate_wav(path: &std::path::Path) -> Result<u64, WavFailure> {
    match fs::metadata(path) {
        Err(error) => {
            crate::debug_log::log(|| format!("recording rejected reason=wav_metadata kind={:?} os={:?}", error.kind(), error.raw_os_error()));
            Err(WavFailure::Unavailable)
        }
        Ok(meta) if !meta.is_file() => {
            crate::debug_log::log(|| "recording rejected reason=wav_not_file".into());
            Err(WavFailure::Unavailable)
        }
        Ok(meta) if meta.len() <= 44 => {
            crate::debug_log::log(|| format!("recording rejected reason=empty_wav bytes={}", meta.len()));
            Err(WavFailure::Empty)
        }
        Ok(meta) => Ok(meta.len()),
    }
}

pub struct Recording {
    stats: Arc<CaptureStats>,
    stream: Option<Stream>,
    sender: Option<SyncSender<Vec<i16>>>,
    writer: Option<JoinHandle<Result<(PathBuf, Option<UploadStream>), String>>>,
    level: Arc<Mutex<crate::spectrum::Spectrum>>,
}

impl Recording {
    pub fn start(live: Option<givoice_realtime::Input>) -> Result<Self, String> {
        let device = cpal::default_host()
            .default_input_device()
            .ok_or("마이크를 찾을 수 없습니다")?;
        let supported = device.default_input_config().map_err(|e| audio_error("input_config", e))?;
        let sample_rate = supported.sample_rate().0;
        let channels = supported.channels() as usize;
        let format = supported.sample_format();
        let config: StreamConfig = supported.into();
        let (sender, receiver) = mpsc::sync_channel::<Vec<i16>>(16);
        let level = Arc::new(Mutex::new(crate::spectrum::Spectrum::new(sample_rate as f64)));
        let stats = Arc::new(CaptureStats::default());
        crate::debug_log::log(|| format!("capture device=default rate={sample_rate} channels={channels} format={format:?}"));
        let error = |err| crate::debug_log::log(|| format!("audio stream error={err}"));
        let stream = match format {
            SampleFormat::F32 => {
                let sink = sender.clone();
                let counters = stats.clone();
                let meter = level.clone();
                device.build_input_stream(
                    &config,
                    move |data: &[f32], _| {
                        let mut output = Vec::with_capacity(data.len() / channels);
                        let mut analyzer = meter.lock().unwrap();
                        for frame in data.chunks(channels) {
                            let mono = frame.iter().sum::<f32>() / frame.len() as f32;
                            let sample = (mono.clamp(-1.0, 1.0) * i16::MAX as f32) as i16;
                            analyzer.sample(sample as f64 / 32768.0);
                            output.push(sample);
                        }
                        drop(analyzer);
                        counters.submit(&sink, output);
                    },
                    error,
                    None,
                )
            }
            SampleFormat::I16 => {
                let sink = sender.clone();
                let counters = stats.clone();
                let meter = level.clone();
                device.build_input_stream(
                    &config,
                    move |data: &[i16], _| {
                        let mut output = Vec::with_capacity(data.len() / channels);
                        let mut analyzer = meter.lock().unwrap();
                        for frame in data.chunks(channels) {
                            let sample = (frame.iter().map(|v| *v as i32).sum::<i32>()
                                / frame.len() as i32)
                                as i16;
                            analyzer.sample(sample as f64 / 32768.0);
                            output.push(sample);
                        }
                        drop(analyzer);
                        counters.submit(&sink, output);
                    },
                    error,
                    None,
                )
            }
            SampleFormat::U16 => {
                let sink = sender.clone();
                let counters = stats.clone();
                let meter = level.clone();
                device.build_input_stream(
                    &config,
                    move |data: &[u16], _| {
                        let mut output = Vec::with_capacity(data.len() / channels);
                        let mut analyzer = meter.lock().unwrap();
                        for frame in data.chunks(channels) {
                            let sample = (frame.iter().map(|v| *v as i32 - 32768).sum::<i32>()
                                / frame.len() as i32)
                                as i16;
                            analyzer.sample(sample as f64 / 32768.0);
                            output.push(sample);
                        }
                        drop(analyzer);
                        counters.submit(&sink, output);
                    },
                    error,
                    None,
                )
            }
            _ => return Err("지원하지 않는 마이크 샘플 형식입니다".into()),
        }
        .map_err(|e| audio_error("build_stream", e))?;
        let path = crate::debug_log::new_recording_path().map_err(|e| audio_error("wav_directory", e))?;
        let writer = thread::spawn(move || write_capture(receiver, sample_rate, path, live));
        if let Err(error) = stream.play() {
            drop(stream);
            drop(sender);
            if let Ok(Ok((path, _))) = writer.join() {
                let _ = fs::remove_file(path);
            }
            return Err(audio_error("play", error));
        }
        Ok(Self {
            stats,
            stream: Some(stream),
            sender: Some(sender),
            writer: Some(writer),
            level,
        })
    }

    pub fn levels(&self, immediate: bool) -> [f32; 5] {
        let meter = self.level.lock().unwrap();
        if immediate { meter.instant_levels() } else { meter.levels() }
    }

    /// The saved WAV and, unless it failed, the upload encoded while recording.
    pub fn stop(mut self) -> Result<(PathBuf, Option<UploadStream>), String> {
        self.stream.take();
        self.sender.take();
        crate::debug_log::log(|| self.stats.summary());
        self.writer
            .take()
            .unwrap()
            .join()
            .map_err(|_| "오디오 저장 스레드가 중단됐습니다".to_string())?
    }
}

impl Drop for Recording {
    fn drop(&mut self) {
        self.stream.take();
        self.sender.take();
        if let Some(writer) = self.writer.take() {
            if let Ok(Ok((path, _))) = writer.join() {
                let _ = fs::remove_file(path);
            }
        }
    }
}

#[cfg(test)]
fn write_wav(receiver: mpsc::Receiver<Vec<i16>>, rate: u32, path: PathBuf)
    -> Result<(PathBuf, Option<UploadStream>), String> {
    write_capture(receiver, rate, path, None)
}

fn write_capture(
    receiver: mpsc::Receiver<Vec<i16>>,
    input_rate: u32,
    path: PathBuf,
    live: Option<givoice_realtime::Input>,
) -> Result<(PathBuf, Option<UploadStream>), String> {
    let spec = hound::WavSpec {
        channels: 1,
        sample_rate: 16_000,
        bits_per_sample: 16,
        sample_format: hound::SampleFormat::Int,
    };
    let mut writer = hound::WavWriter::create(&path, spec).map_err(|e| audio_error("wav_create", e))?;
    let mut peak = 0u16;
    let mut phase = 0u64;
    let mut sum = 0i64;
    let mut count = 0i64;
    let mut upload = if live.is_none() { UploadStream::new() } else { None };
    let mut converted = Vec::new();
    for chunk in receiver {
        converted.clear();
        for sample in chunk {
            sum += sample as i64;
            count += 1;
            phase += 16_000;
            while phase >= input_rate as u64 {
                phase -= input_rate as u64;
                let output = if count == 0 {
                    sample
                } else {
                    (sum / count) as i16
                };
                peak = peak.max(output.unsigned_abs());
                writer.write_sample(output).map_err(|e| audio_error("wav_write", e))?;
                converted.push(output);
                sum = 0;
                count = 0;
            }
        }
        // Encode on this writer thread, never in the audio callback. A failed
        // stream is dropped; the saved WAV is then prepared after stopping.
        if let Some(input) = &live {
            let bytes: Vec<u8> = converted.iter().flat_map(|x| x.to_le_bytes()).collect();
            input.push(&bytes);
        }
        if upload.as_mut().is_some_and(|stream| !stream.push(&converted)) {
            crate::debug_log::log(|| "upload stream failed; WAV preparation will be used".into());
            upload = None;
        }
    }
    let frames = writer.duration();
    writer.finalize().map_err(|e| audio_error("wav_finalize", e))?;
    crate::debug_log::log(|| format!("wav finalized frames={frames} silent={}", frames > 0 && peak == 0));
    Ok((path, upload))
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    fn test_path(name: &str) -> PathBuf {
        std::env::temp_dir().join(format!("givoice-test-{}-{name}.wav", std::process::id()))
    }

    #[test]
    pub(crate) fn capture_diagnostics_distinguish_empty_missing_silent_and_dropped() {
        let path = test_path("diagnostics");
        assert_eq!(validate_wav(&path), Err(WavFailure::Unavailable));
        let stats = CaptureStats::default();
        let (sender, receiver) = mpsc::sync_channel(1);
        drop(sender);
        write_wav(receiver, 16000, path.clone()).unwrap();
        assert_eq!(validate_wav(&path), Err(WavFailure::Empty));
        assert_eq!(stats.summary(), "capture callbacks=0 input_frames=0 dropped_frames=0");
        let (sender, receiver) = mpsc::sync_channel(1);
        stats.submit(&sender, vec![0; 160]);
        stats.submit(&sender, vec![0; 40]);
        drop(sender);
        write_wav(receiver, 16000, path.clone()).unwrap();
        assert_eq!(validate_wav(&path).unwrap(), 364);
        assert_eq!(stats.summary(), "capture callbacks=2 input_frames=200 dropped_frames=40");
        let (sender, receiver) = mpsc::sync_channel(1);
        drop(sender);
        assert!(write_wav(receiver, 16000, path.join("test.wav")).is_err());
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn writes_speech_rate_wav() {
        let (sender, receiver) = mpsc::sync_channel(1);
        sender.send(vec![100, 100, 200, 200]).unwrap();
        drop(sender);
        let (path, upload) = write_wav(receiver, 32_000, test_path("speech-rate")).unwrap();
        // The upload stream receives exactly the samples written to the WAV.
        assert_eq!(upload.unwrap().samples(), 2);
        let reader = hound::WavReader::open(&path).unwrap();
        assert_eq!(reader.spec().sample_rate, 16_000);
        assert_eq!(reader.duration(), 2);
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn writes_low_rate_wav_without_dividing_by_zero() {
        let (sender, receiver) = mpsc::sync_channel(1);
        sender.send(vec![100, 200]).unwrap();
        drop(sender);
        let (path, upload) = write_wav(receiver, 8_000, test_path("low-rate")).unwrap();
        drop(upload);
        let reader = hound::WavReader::open(&path).unwrap();
        assert_eq!(reader.duration(), 4);
        fs::remove_file(path).unwrap();
    }
}
