use std::{
    env,
    fs::{self, OpenOptions},
    io::Write,
    path::{Path, PathBuf},
    sync::{
        atomic::{AtomicU64, Ordering},
        mpsc::{sync_channel, RecvTimeoutError, SyncSender},
        OnceLock,
    },
    thread,
    time::{Duration, Instant, SystemTime, UNIX_EPOCH},
};

static SENDER: OnceLock<Option<SyncSender<String>>> = OnceLock::new();
/// 보존 기간(시간). 설정을 읽기 전인 0이면 아무것도 지우지 않는다.
static RETENTION_HOURS: AtomicU64 = AtomicU64::new(0);

fn retention_ms() -> u128 {
    u128::from(RETENTION_HOURS.load(Ordering::Relaxed)) * 60 * 60 * 1000
}

/// 로그와 녹음 원본의 보존 기간을 바꾼다. 다음 정리(1분 간격) 때 반영된다.
pub fn set_retention(hours: u32) {
    RETENTION_HOURS.store(u64::from(hours), Ordering::Relaxed);
}

fn now_ms() -> u128 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|time| time.as_millis())
        .unwrap_or_default()
}

fn prune(path: &Path) {
    let retention = retention_ms();
    if retention == 0 {
        return;
    }
    prune_recordings(&directory(), retention);
    let Ok(contents) = fs::read_to_string(path) else {
        return;
    };
    let cutoff = now_ms().saturating_sub(retention);
    let kept = contents
        .lines()
        .filter(|line| {
            line.split_once(' ')
                .and_then(|(timestamp, _)| timestamp.parse::<u128>().ok())
                .is_some_and(|timestamp| timestamp >= cutoff)
        })
        .collect::<Vec<_>>()
        .join("\n");
    let _ = fs::write(path, if kept.is_empty() { kept } else { kept + "\n" });
}

fn prune_recordings(directory: &Path, retention_ms: u128) {
    let Ok(entries) = fs::read_dir(directory) else {
        return;
    };
    let retention = Duration::from_millis(retention_ms as u64);
    for entry in entries.flatten() {
        let name = entry.file_name();
        let name = name.to_string_lossy();
        if !name.starts_with("recording-") || !name.ends_with(".wav") {
            continue;
        }
        let expired = entry
            .metadata()
            .and_then(|meta| meta.modified())
            .ok()
            .and_then(|modified| modified.elapsed().ok())
            .is_some_and(|age| age >= retention);
        if expired {
            let _ = fs::remove_file(entry.path());
        }
    }
}

#[test]
fn failures_reach_debug_file() {
    // Isolate the process-wide logger from user settings and other tests.
    if env::var_os("GIVOICE_LOG_TEST_CHILD").is_some() {
        exercise_failure_log();
        return;
    }
    let path = env::temp_dir().join(format!("givoice-test-{}-{}.log", std::process::id(), now_ms()));
    let result = std::process::Command::new(env::current_exe().unwrap())
        .env("GIVOICE_DEBUG_LOG", &path)
        .env("GIVOICE_LOG_TEST_CHILD", "1")
        .args(["--exact", "debug_log::failures_reach_debug_file", "--nocapture"])
        .status().unwrap();
    assert!(result.success());
    let contents = fs::read_to_string(&path).unwrap();
    fs::remove_file(path).unwrap();
    for expected in ["wav_metadata kind=NotFound", "empty_wav bytes=44",
        "wav finalized frames=0 silent=false", "wav finalized frames=160 silent=true",
        "stage=wav_create", "stage=SendInput requested=2 sent=1",
        "transcription response failed reason=invalid_json", "transcription response failed reason=missing_text"] {
        assert!(contents.contains(expected), "missing {expected}");
    }
    assert!(!contents.contains("private content"));
}

#[cfg(test)]
fn exercise_failure_log() {
    init();
    crate::audio::tests::capture_diagnostics_distinguish_empty_missing_silent_and_dropped();
    crate::ui::partial_or_rejected_input_fails();
    crate::transcriber::response_failure_never_includes_body();
    log(|| "diagnostic test complete".into());
    for _ in 0..200 {
        if fs::read_to_string(path()).unwrap_or_default().contains("diagnostic test complete") { return; }
        thread::sleep(Duration::from_millis(10));
    }
    panic!("logger did not drain");
}

pub fn init() {
    SENDER.get_or_init(|| {
        let path = ensure_file().unwrap_or_else(|_| path());
        let (sender, receiver) = sync_channel::<String>(1024);
        thread::spawn(move || {
            let mut last_prune = Instant::now();
            loop {
                match receiver.recv_timeout(Duration::from_secs(60)) {
                    Ok(message) => {
                        if let Ok(mut file) =
                            OpenOptions::new().create(true).append(true).open(&path)
                        {
                            let _ = writeln!(file, "{} {message}", now_ms());
                        }
                    }
                    Err(RecvTimeoutError::Timeout) => {}
                    Err(RecvTimeoutError::Disconnected) => break,
                }
                if last_prune.elapsed() >= Duration::from_secs(60) {
                    prune(&path);
                    last_prune = Instant::now();
                }
            }
        });
        Some(sender)
    });
}

pub fn path() -> PathBuf {
    env::var_os("GIVOICE_DEBUG_LOG")
        .map(PathBuf::from)
        .unwrap_or_else(|| crate::settings::directory().join("logs").join("debug.log"))
}

/// 로그와 녹음 원본을 함께 두는 폴더.
pub fn directory() -> PathBuf {
    path()
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(crate::settings::directory)
}

/// 전사가 실패해도 다시 쓸 수 있게 녹음 원본을 남길 경로. 로그와 같은 보존 기간이 지나면 지운다.
pub fn new_recording_path() -> std::io::Result<PathBuf> {
    use windows_sys::Win32::System::SystemInformation::GetLocalTime;
    let directory = directory();
    fs::create_dir_all(&directory)?;
    let mut time = unsafe { std::mem::zeroed() };
    unsafe { GetLocalTime(&mut time) };
    Ok(directory.join(format!(
        "recording-{:04}{:02}{:02}-{:02}{:02}{:02}-{:03}.wav",
        time.wYear,
        time.wMonth,
        time.wDay,
        time.wHour,
        time.wMinute,
        time.wSecond,
        time.wMilliseconds
    )))
}

pub fn ensure_file() -> std::io::Result<PathBuf> {
    let path = path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)?;
    }
    // 예전에는 앱 데이터 폴더 바로 아래에 로그를 두었다.
    if env::var_os("GIVOICE_DEBUG_LOG").is_none() {
        let legacy = crate::settings::directory().join("debug.log");
        if legacy.exists() && fs::rename(&legacy, &path).is_err() {
            let _ = fs::remove_file(legacy);
        }
    }
    OpenOptions::new().create(true).append(true).open(&path)?;
    Ok(path)
}

pub fn log(message: impl FnOnce() -> String) {
    if let Some(Some(sender)) = SENDER.get() {
        static DROPPED: AtomicU64 = AtomicU64::new(0);
        let lost = DROPPED.swap(0, Ordering::Relaxed);
        let mut text = message();
        if lost != 0 { text.push_str(&format!(" log_dropped={lost}")); }
        if sender.try_send(text).is_err() {
            DROPPED.fetch_add(lost + 1, Ordering::Relaxed);
        }
    }
}
