use crate::{
    audio::Recording,
    chime::Cue,
    keys, login_item, mute, overlay,
    settings::{self, Engine, Provider, Settings},
    transcriber,
};
use std::{
    collections::{HashMap, VecDeque},
    mem, ptr,
    sync::{
        atomic::{AtomicBool, AtomicIsize, AtomicU16, AtomicU32, AtomicU64, AtomicU8, Ordering},
        Arc,
    },
    time::{Duration, Instant},
};
use windows_sys::Win32::{
    Foundation::{
        CloseHandle, GlobalFree, HANDLE, HWND, LPARAM, LRESULT, POINT, WAIT_OBJECT_0, WPARAM, RECT,
    },
    Globalization::{GetLocaleInfoEx, LOCALE_SLOCALIZEDLANGUAGENAME},
    Graphics::Gdi::{GetStockObject, UpdateWindow, COLOR_BTNFACE, DEFAULT_GUI_FONT},
    Media::Audio::{PlaySoundW, SND_MEMORY, SND_NODEFAULT, SND_SYNC},
    System::{
        DataExchange::{CloseClipboard, EmptyClipboard, OpenClipboard, SetClipboardData},
        LibraryLoader::GetModuleHandleW,
        Memory::{GlobalAlloc, GlobalLock, GlobalUnlock, GMEM_MOVEABLE},
        Threading::{CreateEventW, GetCurrentProcessId, WaitForSingleObject},
    },
    UI::{
        Accessibility::{SetWinEventHook, UnhookWinEvent, HWINEVENTHOOK},
        Controls::{
            InitCommonControlsEx, ICC_BAR_CLASSES, ICC_TAB_CLASSES, INITCOMMONCONTROLSEX, NMHDR, TBM_SETPOS, TCIF_TEXT, TCITEMW,
            TCM_GETCURSEL, TCM_INSERTITEMW, TCN_SELCHANGE,
            TBM_SETRANGEMAX, TBM_SETRANGEMIN, TBS_NOTICKS,
        },
        Input::KeyboardAndMouse::*,
        Shell::*,
        WindowsAndMessaging::*,
    },
};

const TRAY_MESSAGE: u32 = WM_APP + 1;
const KEY_MESSAGE: u32 = WM_APP + 2;
const DEV_STOP_TIMER: usize = 0x4b53;
static DEV_STOP_EVENT: AtomicIsize = AtomicIsize::new(0);
const RESULT_MESSAGE: u32 = WM_APP + 3;
const MODELS_MESSAGE: u32 = WM_APP + 4;
const RIGHT_ALT_TIMER: usize = 3;
const CHIME_FINISHED_MESSAGE: u32 = WM_APP + 5;
const PASTE_TIMER: usize = 4;
const TRACKBAR_GET_POSITION: u32 = WM_USER;
/// 트랙바를 놓거나 키보드로 옮기기를 마쳤을 때 오는 WM_HSCROLL 알림 코드.
const TRACKBAR_END_TRACK: usize = 8;
const ID_SETTINGS: usize = 101;
const ID_EXIT: usize = 103;
const ID_RESTART: usize = 104;
const ID_PASTE_LAST: usize = 105;
const ID_SAVE: usize = 201;
const ID_CANCEL: usize = 202;
const ID_REFRESH: usize = 203;
const ID_API_KEY: usize = 204;
const ID_MODEL: usize = 205;
const ID_ELEVENLABS_KEY: usize = 206;
const ID_LOG: usize = 208;
const ID_REPLACEMENT_HELP: usize = 210;
const ID_ENGINE: usize = 211;
const ID_LANGUAGE: usize = 212;
const ID_SHORTCUTS: usize = 213;
const ID_RULE_LIST: usize = 214;
const ID_RULE_ADD: usize = 215;
const ID_RULE_REMOVE: usize = 216;
const ID_TABS: usize = 230;
const ID_MICROPHONE_PRIVACY: usize = 231;
const ID_REPORT_MAIL: usize = 232;
const ID_REPORT_LOGS: usize = 233;
const GIVOICE_INPUT_MARKER: usize = 0x47495643;
const SYSTEM_STATUS_MESSAGE: u32 = WM_APP + 6;
const ENGINES: [(Engine, &str); 3] = [
    (Engine::OpenAi, "OpenAI"),
    (Engine::ElevenLabs, "ElevenLabs"),
    (Engine::Groq, "Groq"),
];
const SHORTCUTS: [(&str, &str, u16); 8] = [
    ("right_alt", "오른쪽 Alt", VK_RMENU),
    ("left_alt", "왼쪽 Alt", VK_LMENU),
    ("right_ctrl", "오른쪽 Ctrl", VK_RCONTROL),
    ("left_ctrl", "왼쪽 Ctrl", VK_LCONTROL),
    ("right_shift", "오른쪽 Shift", VK_RSHIFT),
    ("left_shift", "왼쪽 Shift", VK_LSHIFT),
    ("f8", "F8", VK_F8),
    ("f9", "F9", VK_F9),
];
static ROOT: AtomicIsize = AtomicIsize::new(0);
/// 사용자가 마지막으로 쓰던 다른 앱의 창. 트레이 아이콘을 누르면 작업 표시줄이
/// 포커스를 가져가므로, 다시 붙여넣을 곳은 그 전에 앞에 있던 이 창이다.
static LAST_TARGET: AtomicIsize = AtomicIsize::new(0);
static TARGET_KEY: AtomicU16 = AtomicU16::new(VK_RMENU);
static TARGET_KEYS: AtomicU16 = AtomicU16::new(1);
static HELD_TRIGGER: AtomicU16 = AtomicU16::new(0);
static NEXT_REQUEST: AtomicU64 = AtomicU64::new(1);
static TASKBAR_CREATED: AtomicU32 = AtomicU32::new(0);
// 0 = idle, 1 = waiting for a chord, 2 = recording, 3 = passing a chord through.
static RIGHT_ALT_STATE: AtomicU8 = AtomicU8::new(0);
static AUTO_STOPPED_ALT_HELD: AtomicBool = AtomicBool::new(false);
static RIGHT_ALT_DOWN_TIME: AtomicU32 = AtomicU32::new(0);
static ESCAPE_CAPTURE: AtomicBool = AtomicBool::new(false);
static ESCAPE_DOWN_CAPTURED: AtomicBool = AtomicBool::new(false);
static LAST_TYPING_MS: AtomicU32 = AtomicU32::new(0);
static CAPTION_ACTIVE: AtomicBool = AtomicBool::new(false);
static CAPTION_DOWN: AtomicBool = AtomicBool::new(false);
static SUBMIT_CAPTURE: AtomicBool = AtomicBool::new(false);
static SUBMIT_DOWN_CAPTURED: AtomicBool = AtomicBool::new(false);

fn accept_trigger_event(owner: &mut Option<u32>, key: u32, down: bool) -> bool {
    if down {
        if owner.is_some() && *owner != Some(key) { return false; }
        *owner = Some(key);
    } else {
        if *owner != Some(key) { return false; }
        *owner = None;
    }
    true
}

fn is_recording_key(physical: u32, target: u32) -> bool {
    physical == target
}

#[cfg(test)]
mod shortcut_tests {
    use super::*;
    #[test]
    fn overlapping_trigger_does_not_release_the_owner() {
        let mut owner = None;
        assert!(accept_trigger_event(&mut owner, VK_RMENU as u32, true));
        assert!(!accept_trigger_event(&mut owner, VK_F8 as u32, true));
        assert!(!accept_trigger_event(&mut owner, VK_F8 as u32, false));
        assert_eq!(owner, Some(VK_RMENU as u32));
        assert!(accept_trigger_event(&mut owner, VK_RMENU as u32, false));
        assert_eq!(owner, None);
        assert!(!accept_trigger_event(&mut owner, VK_F8 as u32, false));
        assert!(accept_trigger_event(&mut owner, VK_F8 as u32, true));
        assert!(accept_trigger_event(&mut owner, VK_F8 as u32, false));
    }


    #[test]
    fn right_alt_does_not_accept_other_modifier_keys() {
        assert!(is_recording_key(VK_RMENU as u32, VK_RMENU as u32));
        assert!(!is_recording_key(VK_HANGUL as u32, VK_RMENU as u32));
        assert!(!is_recording_key(VK_LMENU as u32, VK_RMENU as u32));
    }

    #[test]
    fn last_result_label_shortens_to_one_line_and_escapes_mnemonics() {
        assert_eq!(
            last_result_label("A & B\nnext"),
            "다시 붙여넣기: \u{201C}A && B next\u{201D}"
        );
        assert_eq!(
            last_result_label(&"가".repeat(30)),
            format!("다시 붙여넣기: \u{201C}{}…\u{201D}", "가".repeat(24))
        );
    }
}

/// 트레이 아이콘은 같은 그림을 상태별 색으로만 나눠 둔 것이다. 녹음 위젯을
/// "표시 안 함"으로 둔 사용자에게는 이 색이 유일한 상태 표시다.
struct TrayIcons {
    idle: HICON,
    recording: HICON,
    transcribing: HICON,
    owned: bool,
}

impl TrayIcons {
    unsafe fn destroy(&self) {
        if self.owned {
            DestroyIcon(self.idle);
            DestroyIcon(self.recording);
            DestroyIcon(self.transcribing);
        }
    }
}

unsafe fn decode_icon(png: &[u8]) -> HICON {
    CreateIconFromResourceEx(
        png.as_ptr(),
        png.len() as u32,
        1,
        0x0003_0000,
        32,
        32,
        LR_DEFAULTCOLOR,
    )
}

unsafe fn tray_icons() -> TrayIcons {
    let decoded = [
        include_bytes!(concat!(env!("OUT_DIR"), "/givoice-tray.png")).as_slice(),
        include_bytes!(concat!(env!("OUT_DIR"), "/givoice-tray-recording.png")).as_slice(),
        include_bytes!(concat!(env!("OUT_DIR"), "/givoice-tray-transcribing.png")).as_slice(),
    ]
    .map(|png| decode_icon(png));
    if decoded.iter().all(|icon| !icon.is_null()) {
        return TrayIcons {
            idle: decoded[0],
            recording: decoded[1],
            transcribing: decoded[2],
            owned: true,
        };
    }
    for icon in decoded {
        if !icon.is_null() {
            DestroyIcon(icon);
        }
    }
    let fallback = LoadIconW(ptr::null_mut(), IDI_APPLICATION);
    TrayIcons {
        idle: fallback,
        recording: fallback,
        transcribing: fallback,
        owned: false,
    }
}

#[cfg(test)]
mod icon_tests {
    use super::*;

    #[test]
    fn custom_icon_loads() {
        unsafe {
            let icons = tray_icons();
            assert!(icons.owned, "Windows did not decode the Givoice PNG icons");
            assert!(!icons.idle.is_null());
            assert_ne!(icons.idle, icons.recording);
            assert_ne!(icons.idle, icons.transcribing);
            icons.destroy();
        }
    }
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(Some(0)).collect()
}
fn loword(value: usize) -> usize {
    value & 0xffff
}

fn language_options(selected: &str) -> Vec<(String, String)> {
    let mut options: Vec<(String, String)> =
        "af ar hy az be bs bg ca zh hr cs da nl en et fi fr gl de el he hi hu id it ja kn kk ko lv lt mk ms mr mi ne no fa pl pt ro ru sr sk sl es sw sv tl ta th tr uk ur vi cy"
            .split_whitespace().map(|code| {
                let name = unsafe {
                    let mut buffer = [0u16; 128];
                    let count = GetLocaleInfoEx(wide(code).as_ptr(), LOCALE_SLOCALIZEDLANGUAGENAME,
                                                buffer.as_mut_ptr(), buffer.len() as i32);
                    if count > 1 { String::from_utf16_lossy(&buffer[..count as usize - 1]) }
                    else { code.to_owned() }
                };
                (code.to_owned(), name)
            }).collect();
    options.sort_by(|left, right| left.1.cmp(&right.1));
    if !options.iter().any(|(code, _)| code == selected) {
        options.insert(0, (selected.to_owned(), selected.to_owned()));
    }
    options
}

struct App {
    chime: crate::chime::Chime,
    chime_generation: u64,
    chime_pending: bool,
    tray: NOTIFYICONDATAW,
    icons: TrayIcons,
    hook: HHOOK,
    overlay: HWND,
    overlay_expires: Option<Instant>,
    settings: Settings,
    model_cache: HashMap<String, Vec<String>>,
    dialog: HWND,
    recording: Option<Recording>,
    live: Option<givoice_realtime::Live>,
    bubble_input: bool,
    cursor_input: bool,
    live_confirmed: String,
    live_caption: String,
    caption_edit: givoice_realtime::Caption,
    typing: Option<crate::typing::Typing>,
    recording_started_at: Option<Instant>,
    recording_deadline: Option<Instant>,
    recording_seconds_shown: Option<u64>,
    limit_sound_playing: Arc<AtomicBool>,
    /// 녹음한 순서대로 쌓인 전사 작업. 전사는 겹쳐 돌 수 있지만 붙여넣기는
    /// 맨 앞 작업부터 차례로 한다.
    jobs: VecDeque<Job>,
    next_job: u64,
    /// 녹음 중이거나 앞선 결과를 기다리느라 미뤄 둔 실패 메시지.
    pending_failure: Option<String>,
    mute_before: Option<mute::MuteState>,
    paste_steps: VecDeque<PasteStep>,
    /// 누른 채로 대기 중인 키. 중간에 멈추면 이걸 되돌려 떼 준다.
    paste_held: Vec<u16>,
    /// 붙여넣기 타이머가 걸려 있는지. 마지막 조각 뒤에도 잠시 기다린다.
    paste_scheduled: bool,
    pressed: bool,
    held_trigger: Option<u32>,
    toggle_recording: bool,
    continue_turn: bool,
    restart_after_paste: bool,
    /// 지금 누르고 있는 키가 녹음을 시작했다면 그 시각. 오래 누른 뒤 떼면 녹음을 끝낸다.
    press_started_recording_at: Option<Instant>,
    generation: u64,
    status: String,
    /// 마지막으로 붙여넣은 결과. 포커스가 다른 데로 가서 놓쳤을 때 트레이 메뉴에서 다시 붙여넣는다.
    last_result: Option<String>,
    focus_hook: HWINEVENTHOOK,
}

impl App {
    fn transcribing(&self) -> bool {
        !self.jobs.is_empty()
    }
}

struct Job {
    caption_edit: givoice_realtime::Caption,
    id: u64,
    typing: Option<crate::typing::Typing>,
    submit: bool,
    generation: u64,
    cancelled: Arc<AtomicBool>,
    result: Option<Result<String, String>>,
}

struct Dialog {
    root: HWND,
    tabs: HWND,
    pages: [HWND; 5],
    engine: HWND,
    key_button: HWND,
    api_keys: HashMap<String, String>,
    changing_engine: bool,
    api_key: HWND,
    key_drafts: HashMap<String, String>,
    model: HWND,
    model_hint: HWND,
    api_label: HWND,
    model_label: HWND,
    system_hint: HWND,
    system_ready: bool,
    refresh: HWND,
    shown_provider: Option<Provider>,
    openai_model: String,
    elevenlabs_model: String,
    groq_model: String,
    request_id: u64,
    pending_key: Option<String>,
    language: HWND,
    language_codes: Vec<String>,
    shortcut: HWND,
    shortcut_values: Vec<String>,
    recording_time_limit: HWND,
    log_retention: HWND,
    overlay_position: HWND,
    keyterms: HWND,
    rule_list: HWND,
    rule_kind: HWND,
    rule_left: HWND,
    rule_right: HWND,
    rule_index: usize,
    rules: Vec<settings::Rule>,
    no_verbatim: HWND,
    mute: HWND,
    recording_start_sound_volume: HWND,
    recording_start_sound_value: HWND,
    similarity: HWND,
    live_input: HWND,
    auto_send: HWND,
    login_start: HWND,
}

struct ResultMessage {
    job: u64,
    result: Result<String, String>,
}
struct ModelsMessage {
    result: Result<Vec<String>, String>,
    request_id: u64,
    key: String,
    preserve: bool,
}

struct SystemStatusMessage {
    request_id: u64,
    result: Result<String, String>,
}

pub fn run() -> Result<(), String> {
    crate::debug_log::init();
    crate::debug_log::log(|| format!("app start version={}", option_env!("GIVOICE_VERSION").unwrap_or(env!("CARGO_PKG_VERSION"))));
    // 앱을 옮기거나 다시 설치해도 등록된 자동 실행 값이 지금 실행본을 가리키게 한다.
    if login_item::enabled() {
        if let Err(error) = login_item::set(true) {
            crate::debug_log::log(|| format!("login startup refresh failed: {error}"));
        }
    }
    unsafe {
        mute::initialize();
        crate::debug_log::log(|| "audio COM initialized".into());
        let common_controls = INITCOMMONCONTROLSEX {
            dwSize: mem::size_of::<INITCOMMONCONTROLSEX>() as u32,
            dwICC: ICC_BAR_CLASSES | ICC_TAB_CLASSES,
        };
        if InitCommonControlsEx(&common_controls) == 0 {
            return Err("설정 슬라이더를 초기화하지 못했습니다".into());
        }
        let instance = GetModuleHandleW(ptr::null());
        if instance.is_null() {
            return Err("Windows 모듈을 찾을 수 없습니다".into());
        }
        let root_class = wide("GivoiceNativeRoot");
        let settings_class = wide("GivoiceNativeSettings");
        let icons = tray_icons();
        TASKBAR_CREATED.store(
            RegisterWindowMessageW(wide("TaskbarCreated").as_ptr()),
            Ordering::Relaxed,
        );
        let root_definition = WNDCLASSW {
            style: 0,
            lpfnWndProc: Some(root_proc),
            cbClsExtra: 0,
            cbWndExtra: 0,
            hInstance: instance,
            hIcon: icons.idle,
            hCursor: LoadCursorW(ptr::null_mut(), IDC_ARROW),
            hbrBackground: ptr::null_mut(),
            lpszMenuName: ptr::null(),
            lpszClassName: root_class.as_ptr(),
        };
        let settings_definition = WNDCLASSW {
            lpfnWndProc: Some(dialog_proc),
            lpszClassName: settings_class.as_ptr(),
            hbrBackground: (COLOR_BTNFACE as usize + 1) as _,
            ..root_definition
        };
        let page_class = wide("GivoiceSettingsPage");
        let page_definition = WNDCLASSW {
            lpfnWndProc: Some(page_proc),
            lpszClassName: page_class.as_ptr(),
            ..settings_definition
        };
        if RegisterClassW(&root_definition) == 0
            || RegisterClassW(&settings_definition) == 0
            || RegisterClassW(&page_definition) == 0
        {
            return Err("Windows 창 클래스를 등록하지 못했습니다".into());
        }
        crate::debug_log::log(|| "window classes registered".into());
        if !overlay::register(instance) {
            return Err("녹음 상태 창을 등록하지 못했습니다".into());
        }
        let hwnd = CreateWindowExW(
            0,
            root_class.as_ptr(),
            wide("Givoice").as_ptr(),
            WS_OVERLAPPEDWINDOW,
            0,
            0,
            0,
            0,
            ptr::null_mut(),
            ptr::null_mut(),
            instance,
            ptr::null(),
        );
        if hwnd.is_null() {
            return Err("Givoice 창을 만들지 못했습니다".into());
        }
        crate::debug_log::log(|| "root window created".into());
        let settings = Settings::load();
        crate::debug_log::set_retention(settings.log_retention_hours);
        TARGET_KEY.store(shortcut_key(&settings.shortcut), Ordering::SeqCst);
        TARGET_KEYS.store(shortcut_mask(&settings.recording_shortcuts()), Ordering::SeqCst);
        let mut tray = NOTIFYICONDATAW::default();
        tray.cbSize = mem::size_of::<NOTIFYICONDATAW>() as u32;
        tray.hWnd = hwnd;
        tray.uID = 1;
        tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        tray.uCallbackMessage = TRAY_MESSAGE;
        tray.hIcon = icons.idle;
        write_wide(&mut tray.szTip, "Givoice · 준비됨");
        let overlay = overlay::create(instance, hwnd);
        overlay::set_position(overlay, &settings.overlay_position);
        let state = Box::new(App {
            tray,
            icons,
            hook: ptr::null_mut(),
            overlay,
            overlay_expires: None,
            chime: crate::chime::Chime::new(settings.recording_start_sound_volume),
            chime_generation: 0,
            chime_pending: false,
            settings,
            model_cache: HashMap::new(),
            dialog: ptr::null_mut(),
            recording: None,
            live: None,
            bubble_input: false,
            cursor_input: false,
            live_confirmed: String::new(),
            live_caption: String::new(),
            caption_edit: Default::default(),
            typing: None,
            recording_started_at: None,
            recording_deadline: None,
            recording_seconds_shown: None,
            limit_sound_playing: Arc::new(AtomicBool::new(false)),
            jobs: VecDeque::new(),
            next_job: 0,
            pending_failure: None,
            mute_before: None,
            paste_steps: VecDeque::new(),
            paste_held: Vec::new(),
            paste_scheduled: false,
            pressed: false,
            held_trigger: None,
            toggle_recording: false,
            continue_turn: false,
            restart_after_paste: false,
            press_started_recording_at: None,
            generation: 0,
            status: "준비됨".into(),
            last_result: None,
            focus_hook: ptr::null_mut(),
        });
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, Box::into_raw(state) as isize);
        ROOT.store(hwnd as isize, Ordering::SeqCst);
        if std::env::var_os("GIVOICE_DEBUG_LOG").is_some() {
            let event_name = wide(&format!("Local\\GivoiceDevStop-{}", std::process::id()));
            let event = CreateEventW(ptr::null(), 0, 0, event_name.as_ptr());
            if !event.is_null() {
                DEV_STOP_EVENT.store(event as isize, Ordering::SeqCst);
                SetTimer(hwnd, DEV_STOP_TIMER, 250, None);
                crate::debug_log::log(|| "development shutdown event ready".into());
            } else {
                crate::debug_log::log(|| "development shutdown event creation failed".into());
            }
        }
        if Shell_NotifyIconW(NIM_ADD, &app(hwnd).tray) == 0 {
            DestroyWindow(hwnd);
            return Err("트레이 아이콘을 만들지 못했습니다".into());
        }
        crate::debug_log::log(|| "tray icon added".into());
        app(hwnd).hook = SetWindowsHookExW(WH_KEYBOARD_LL, Some(keyboard_hook), instance, 0);
        if app(hwnd).hook.is_null() {
            DestroyWindow(hwnd);
            return Err("전역 단축키를 등록하지 못했습니다".into());
        }
        crate::debug_log::log(|| "keyboard hook installed".into());
        remember_target(GetForegroundWindow());
        app(hwnd).focus_hook = SetWinEventHook(
            EVENT_SYSTEM_FOREGROUND,
            EVENT_SYSTEM_FOREGROUND,
            ptr::null_mut(),
            Some(foreground_changed),
            0,
            0,
            WINEVENT_OUTOFCONTEXT,
        );
        if app(hwnd).focus_hook.is_null() {
            crate::debug_log::log(|| "foreground hook unavailable".into());
        }
        let mut message: MSG = mem::zeroed();
        givoice_updater::start();
        while GetMessageW(&mut message, ptr::null_mut(), 0, 0) > 0 {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Ok(())
    }
}

// Escape belongs to Givoice alone while the overlay is up: cancelling a
// recording or a transcription must not also close a dialog or drop an editor
// out of insert mode in the foreground window. Swallowing the key down keeps it
// from reaching any other process, and the matching key up follows it so
// nothing sees an unpaired release.
fn capture_escape(down: bool) -> bool {
    if down {
        let capture = ESCAPE_CAPTURE.load(Ordering::Relaxed);
        ESCAPE_DOWN_CAPTURED.store(capture, Ordering::Relaxed);
        capture
    } else {
        ESCAPE_DOWN_CAPTURED.swap(false, Ordering::Relaxed)
    }
}

unsafe fn refresh_escape_capture(hwnd: HWND) {
    ESCAPE_CAPTURE.store(
        app(hwnd).recording.is_some() || app(hwnd).transcribing() || app(hwnd).continue_turn,
        Ordering::Relaxed,
    );
    let capture = app(hwnd).recording.is_some() && app(hwnd).toggle_recording &&
        app(hwnd).settings.overlay_position != overlay::HIDDEN_POSITION;
    SUBMIT_CAPTURE.store(capture, Ordering::Relaxed);
    if !capture { LAST_TYPING_MS.store(0, Ordering::Relaxed); }
}

unsafe fn app(hwnd: HWND) -> &'static mut App {
    &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut App)
}

unsafe extern "system" fn keyboard_hook(code: i32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    if code >= 0
        && (wparam == WM_KEYDOWN as usize
            || wparam == WM_SYSKEYDOWN as usize
            || wparam == WM_KEYUP as usize
            || wparam == WM_SYSKEYUP as usize)
    {
        let key = &*(lparam as *const KBDLLHOOKSTRUCT);
        let injected = key.flags & LLKHF_INJECTED != 0;
        // Accept external remote keyboards; bypass only Givoice replay/paste.
        if injected && key.dwExtraInfo == GIVOICE_INPUT_MARKER {
            return CallNextHookEx(ptr::null_mut(), code, wparam, lparam);
        }
        let physical = match key.vkCode as u16 {
            VK_MENU => {
                if key.flags & LLKHF_EXTENDED != 0 {
                    VK_RMENU
                } else {
                    VK_LMENU
                }
            }
            VK_CONTROL => {
                if key.flags & LLKHF_EXTENDED != 0 {
                    VK_RCONTROL
                } else {
                    VK_LCONTROL
                }
            }
            VK_SHIFT => {
                if key.scanCode == 0x36 {
                    VK_RSHIFT
                } else {
                    VK_LSHIFT
                }
            }
            other => other,
        } as u32;
        let down = wparam == WM_KEYDOWN as usize || wparam == WM_SYSKEYDOWN as usize;
        let target = TARGET_KEY.load(Ordering::Relaxed) as u32;
        let recording_key = recording_key_enabled(physical) || HELD_TRIGGER.load(Ordering::Relaxed) as u32 == physical;
        let root = ROOT.load(Ordering::Relaxed) as HWND;
        if physical == VK_BACK as u32 && !recording_key {
            let held = CAPTION_DOWN.load(Ordering::Relaxed);
            if !down && CAPTION_DOWN.swap(false, Ordering::Relaxed) { return 1; }
            if down && CAPTION_ACTIVE.load(Ordering::Relaxed) &&
                ![VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN, VK_SHIFT].iter()
                    .any(|key| GetAsyncKeyState(*key as i32) < 0) {
                CAPTION_DOWN.store(true, Ordering::Relaxed);
                PostMessageW(root, KEY_MESSAGE, VK_BACK as usize, 1);
                return 1;
            }
            if held { return 1; }
        }
        // Only remember time, never text. Shift also produces ordinary characters.
        let capture = SUBMIT_CAPTURE.load(Ordering::Relaxed);
        if capture && down && !recording_key && matches!(physical as u16,
            VK_TAB | VK_BACK | VK_DELETE | 0x30..=0x39 | 0x41..=0x5A | VK_NUMPAD0..=VK_DIVIDE |
            VK_OEM_1..=VK_OEM_3 | VK_OEM_4..=VK_OEM_7 | VK_OEM_102)
            && ![VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN].iter()
                .any(|key| GetAsyncKeyState(*key as i32) < 0) {
            LAST_TYPING_MS.store(key.time, Ordering::Relaxed);
        }
        // Keys of the user's own mean the text typed so far may no longer end at the caret.
        if down && !injected && !recording_key && physical != VK_ESCAPE as u32 && physical != VK_SPACE as u32 {
            crate::typing::USER_TYPED.store(true, Ordering::Relaxed);
        }
        if physical == VK_SPACE as u32 && !root.is_null() {
            let held = SUBMIT_DOWN_CAPTURED.load(Ordering::Relaxed);
            let modified = [VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN]
                .iter().any(|key| GetAsyncKeyState(*key as i32) < 0);
            let last = LAST_TYPING_MS.load(Ordering::Relaxed);
            let typing = last != 0 && key.time.wrapping_sub(last) < 1000;
            if !held && down && !modified && capture && typing {
                LAST_TYPING_MS.store(key.time, Ordering::Relaxed);
            }
            if held || (down && !modified && capture && !typing) {
                SUBMIT_DOWN_CAPTURED.store(down, Ordering::Relaxed);
                if !down || !held {
                    PostMessageW(root, KEY_MESSAGE, VK_SPACE as usize, down as isize);
                }
                return 1;
            }
        }
        let alt_state = RIGHT_ALT_STATE.load(Ordering::Relaxed);
        if recording_key || physical == VK_RMENU as u32 || physical == VK_ESCAPE as u32 {
            crate::debug_log::log(|| {
                format!("key vk={} physical={} scan={} flags=0x{:x} down={} target={} alt_state={} root={}", key.vkCode, physical, key.scanCode, key.flags, down, target, alt_state, !root.is_null())
            });
        }
        if !root.is_null() && (recording_key_enabled(VK_RMENU as u32) || alt_state != 0) {
            if is_recording_key(physical, VK_RMENU as u32) {
                if down {
                    if alt_state == 0 {
                        if SetTimer(root, RIGHT_ALT_TIMER, 100, None) == 0 {
                            crate::debug_log::log(|| "right_alt pass: timer failed".into());
                            return CallNextHookEx(ptr::null_mut(), code, wparam, lparam);
                        }
                        RIGHT_ALT_DOWN_TIME.store(key.time, Ordering::Relaxed);
                        RIGHT_ALT_STATE.store(1, Ordering::Relaxed);
                        crate::debug_log::log(|| "right_alt down suppressed; waiting 100ms".into());
                    }
                    return 1;
                }
                match alt_state {
                    1 => {
                        crate::debug_log::log(|| "right_alt tap: queue down/up".into());
                        KillTimer(root, RIGHT_ALT_TIMER);
                        PostMessageW(root, KEY_MESSAGE, VK_RMENU as usize, 1);
                        PostMessageW(root, KEY_MESSAGE, VK_RMENU as usize, 0);
                    }
                    2 => {
                        crate::debug_log::log(|| "right_alt hold: queue up".into());
                        PostMessageW(root, KEY_MESSAGE, VK_RMENU as usize, 0);
                    }
                    3 => {
                        crate::debug_log::log(|| "right_alt combo: replay up".into());
                        send_keys(&[(VK_RMENU, true)]);
                    }
                    _ => return CallNextHookEx(ptr::null_mut(), code, wparam, lparam),
                }
                RIGHT_ALT_STATE.store(0, Ordering::Relaxed);
                AUTO_STOPPED_ALT_HELD.store(false, Ordering::Relaxed);
                return 1;
            }
            if recording_key && (alt_state == 1 || alt_state == 2) { return 1; }
            if down && (alt_state == 1 || alt_state == 2) {
                // AltGr can generate a synthetic left Ctrl alongside right Alt.
                if physical == VK_LCONTROL as u32
                    && key
                        .time
                        .wrapping_sub(RIGHT_ALT_DOWN_TIME.load(Ordering::Relaxed))
                        <= 1
                {
                    return CallNextHookEx(ptr::null_mut(), code, wparam, lparam);
                }
                KillTimer(root, RIGHT_ALT_TIMER);
                RIGHT_ALT_STATE.store(3, Ordering::Relaxed);
                crate::debug_log::log(|| {
                    format!(
                        "right_alt combo: key={} prior_state={alt_state}; replay down",
                        physical
                    )
                });
                if alt_state == 2 {
                    let auto_stopped = AUTO_STOPPED_ALT_HELD.swap(false, Ordering::Relaxed);
                    // Explicit Escape must always cancel. Other keys retain the
                    // auto-stop guard so an Alt chord cannot cancel a timed-out
                    // recording's transcription by accident.
                    if physical == VK_ESCAPE as u32 || !auto_stopped {
                        PostMessageW(root, KEY_MESSAGE, VK_ESCAPE as usize, 1);
                    }
                    PostMessageW(root, KEY_MESSAGE, VK_RMENU as usize, 0);
                } else if physical == VK_ESCAPE as u32 {
                    // A quick right-Alt+Escape chord is still an explicit
                    // cancellation, even before the hold timer starts recording.
                    PostMessageW(root, KEY_MESSAGE, VK_ESCAPE as usize, 1);
                }
                send_keys(&[(VK_RMENU, false)]);
                if physical == VK_ESCAPE as u32 && capture_escape(down) {
                    return 1;
                }
                return CallNextHookEx(ptr::null_mut(), code, wparam, lparam);
            }
        }
        if recording_key || physical == VK_ESCAPE as u32 {
            if !root.is_null() {
                crate::debug_log::log(|| format!("key queued physical={physical} down={down}"));
                PostMessageW(root, KEY_MESSAGE, physical as usize, down as isize);
            }
        }
        if recording_key && (physical == VK_F8 as u32 || physical == VK_F9 as u32) { return 1; }
        if physical == VK_ESCAPE as u32 && capture_escape(down) {
            crate::debug_log::log(|| format!("escape captured down={down}"));
            return 1;
        }
    }
    CallNextHookEx(ptr::null_mut(), code, wparam, lparam)
}

unsafe extern "system" fn root_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    if GetWindowLongPtrW(hwnd, GWLP_USERDATA) == 0 {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    match message {
        event if event == TASKBAR_CREATED.load(Ordering::Relaxed) => {
            Shell_NotifyIconW(NIM_ADD, &app(hwnd).tray);
            0
        }
        TRAY_MESSAGE => {
            match lparam as u32 {
                WM_RBUTTONUP | WM_CONTEXTMENU => tray_menu(hwnd),
                WM_LBUTTONDBLCLK => show_settings(hwnd),
                _ => {}
            }
            0
        }
        KEY_MESSAGE => {
            if wparam == VK_BACK as usize && CAPTION_ACTIVE.load(Ordering::Relaxed) {
                let current = app(hwnd);
                current.caption_edit.delete(current.live_caption.trim_end_matches("...").trim_end());
                show_caption(hwnd, None);
            } else {
                handle_key(hwnd, wparam as u32, lparam != 0);
            }
            0
        }
        CHIME_FINISHED_MESSAGE => {
            if wparam as u64 != app(hwnd).chime_generation { return 0; }
            app(hwnd).chime_pending = false;
            if app(hwnd).recording.is_some()
                && app(hwnd).settings.mute_during_recording
                && app(hwnd).mute_before.is_none()
            {
                app(hwnd).mute_before = mute::mute();
                crate::debug_log::log(|| {
                    format!("recording mute result={:?}", app(hwnd).mute_before)
                });
            }
            0
        }
        RESULT_MESSAGE => {
            let message = Box::from_raw(lparam as *mut ResultMessage);
            complete_job(hwnd, message.job, message.result);
            0
        }
        SYSTEM_STATUS_MESSAGE => {
            let message = Box::from_raw(lparam as *mut SystemStatusMessage);
            let dialog = app(hwnd).dialog;
            if !dialog.is_null() && dialog_state(dialog).request_id == message.request_id {
                let state = dialog_state(dialog);
                state.system_ready = message.result.is_ok();
                let hint = format!(
                    "{} · {}\n{}",
                    selected_model(state.language),
                    if state.system_ready {
                        "사용 가능"
                    } else {
                        "사용 불가"
                    },
                    message.result.as_ref().unwrap_or_else(|error| error)
                );
                SetWindowTextW(state.system_hint, wide(&hint).as_ptr());
                EnableWindow(
                    GetDlgItem(dialog, ID_SAVE as i32),
                    i32::from(state.system_ready),
                );
                EnableWindow(state.refresh, 1);
            }
            0
        }
        MODELS_MESSAGE => {
            let result = Box::from_raw(lparam as *mut ModelsMessage);
            if let Ok(models) = &result.result {
                if !models.is_empty() {
                    crate::resource_cache::insert_bounded(
                        &mut app(hwnd).model_cache, result.key.clone(), models.clone(), 8,
                    );
                }
            }
            let dialog = app(hwnd).dialog;
            if !dialog.is_null() {
                let controls = dialog_state(dialog);
                if result.request_id == controls.request_id
                    && current_key(controls) == result.key
                {
                    controls.pending_key = None;
                    EnableWindow(controls.refresh, 1);
                    match result.result {
                        Ok(models) if !models.is_empty() => {
                            display_models(dialog, &models, result.preserve)
                        }
                        Ok(_) => {
                            SetWindowTextW(
                                controls.model_hint,
                                wide("사용 가능한 전사 모델이 없습니다.").as_ptr(),
                            );
                        }
                        Err(error) => {
                            SetWindowTextW(controls.model_hint, wide(&error).as_ptr());
                        }
                    }
                }
            }
            0
        }
        WM_COMMAND => {
            tray_command(hwnd, loword(wparam));
            0
        }
        WM_TIMER => {
            if wparam == DEV_STOP_TIMER {
                let event = DEV_STOP_EVENT.load(Ordering::Relaxed) as HANDLE;
                if !event.is_null() && WaitForSingleObject(event, 0) == WAIT_OBJECT_0 {
                    crate::debug_log::log(|| "development shutdown requested".into());
                    DestroyWindow(hwnd);
                }
            } else if wparam == 1 {
                if app(hwnd)
                    .recording_deadline
                    .is_some_and(|deadline| Instant::now() >= deadline)
                {
                    crate::debug_log::log(|| "recording time limit reached".into());
                    if recording_key_enabled(VK_RMENU as u32)
                        && RIGHT_ALT_STATE.load(Ordering::Relaxed) == 2
                    {
                        AUTO_STOPPED_ALT_HELD.store(true, Ordering::Relaxed);
                    }
                    stop(hwnd, true);
                    refresh_escape_capture(hwnd);
                    return 0;
                }
                let expires = app(hwnd).overlay_expires;
                if expires.is_some_and(|when| Instant::now() >= when) {
                    hide_overlay(hwnd);
                } else {
                    let immediate = app(hwnd).bubble_input || app(hwnd).settings.overlay_position.starts_with("minimal_");
                    let level = app(hwnd).recording.as_ref().map(|recording| recording.levels(immediate));
                    overlay::tick(app(hwnd).overlay, level);
                    type_live(hwnd);
                    update_recording_elapsed(hwnd);
                }
            } else if wparam == RIGHT_ALT_TIMER {
                KillTimer(hwnd, RIGHT_ALT_TIMER);
                if RIGHT_ALT_STATE
                    .compare_exchange(1, 2, Ordering::Relaxed, Ordering::Relaxed)
                    .is_ok()
                {
                    crate::debug_log::log(|| "right_alt hold threshold: queue down".into());
                    PostMessageW(hwnd, KEY_MESSAGE, VK_RMENU as usize, 1);
                }
            } else if wparam == PASTE_TIMER {
                KillTimer(hwnd, PASTE_TIMER);
                if let Err(error) = run_paste_step(hwnd) {
                    app(hwnd).continue_turn = false;
                    app(hwnd).restart_after_paste = false;
                    discard_paste(hwnd);
                    refresh_escape_capture(hwnd);
                    crate::debug_log::log(|| format!("paste step failed reason={error}"));
                    set_status(hwnd, &format!("붙여넣기 실패: {error}"));
                }
            }
            0
        }
        WM_DESTROY => {
            crate::debug_log::log(|| "app shutdown: restoring audio".into());
            let owned = Box::from_raw(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut App);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            ROOT.store(0, Ordering::SeqCst);
            Shell_NotifyIconW(NIM_DELETE, &owned.tray);
            owned.icons.destroy();
            if !owned.hook.is_null() {
                UnhookWindowsHookEx(owned.hook);
            }
            if !owned.focus_hook.is_null() {
                UnhookWinEvent(owned.focus_hook);
            }
            for job in &owned.jobs {
                job.cancelled.store(true, Ordering::Relaxed);
            }
            mute::restore(owned.mute_before);
            KillTimer(hwnd, DEV_STOP_TIMER);
            let event = DEV_STOP_EVENT.swap(0, Ordering::SeqCst) as HANDLE;
            if !event.is_null() {
                CloseHandle(event);
            }
            KillTimer(hwnd, 1);
            KillTimer(hwnd, RIGHT_ALT_TIMER);
            KillTimer(hwnd, PASTE_TIMER);
            if !owned.paste_held.is_empty() {
                let release: Vec<(u16, bool)> = owned
                    .paste_held
                    .iter()
                    .rev()
                    .map(|key| (*key, true))
                    .collect();
                send_keys(&release);
            }
            if RIGHT_ALT_STATE.swap(0, Ordering::Relaxed) == 3 {
                send_keys(&[(VK_RMENU, true)]);
            }
            overlay::destroy(owned.overlay);
            if !owned.dialog.is_null() {
                DestroyWindow(owned.dialog);
            }
            PostQuitMessage(0);
            0
        }
        _ => DefWindowProcW(hwnd, message, wparam, lparam),
    }
}

unsafe fn tray_menu(hwnd: HWND) {
    let menu = CreatePopupMenu();
    if menu.is_null() {
        return;
    }
    // 메뉴를 띄우면 포커스가 Givoice로 넘어오니, 그 전의 대상을 먼저 붙잡아 둔다.
    remember_target(GetForegroundWindow());
    let target = LAST_TARGET.load(Ordering::Relaxed) as HWND;
    AppendMenuW(
        menu,
        MF_STRING | MF_GRAYED,
        0,
        wide(&format!("상태: {}", app(hwnd).status)).as_ptr(),
    );
    let (paste_flags, paste_label) = match &app(hwnd).last_result {
        Some(text) => (MF_STRING, last_result_label(text)),
        None => (
            MF_STRING | MF_GRAYED,
            "다시 붙여넣기 (결과 없음)".to_string(),
        ),
    };
    AppendMenuW(
        menu,
        paste_flags,
        ID_PASTE_LAST,
        wide(&paste_label).as_ptr(),
    );
    AppendMenuW(menu, MF_SEPARATOR, 0, ptr::null());
    AppendMenuW(menu, MF_STRING, ID_SETTINGS, wide("설정...").as_ptr());
    AppendMenuW(
        menu,
        MF_STRING,
        ID_LOG,
        wide("로그 및 녹음 원본 폴더").as_ptr(),
    );
    AppendMenuW(menu, MF_SEPARATOR, 0, ptr::null());
    AppendMenuW(
        menu,
        MF_STRING | MF_GRAYED,
        0,
        wide(&format!(
            "버전 {}",
            option_env!("GIVOICE_VERSION").unwrap_or(env!("CARGO_PKG_VERSION"))
        ))
        .as_ptr(),
    );
    AppendMenuW(menu, MF_STRING, ID_RESTART, wide("재실행").as_ptr());
    AppendMenuW(menu, MF_STRING, ID_EXIT, wide("종료").as_ptr());
    let mut point: POINT = mem::zeroed();
    GetCursorPos(&mut point);
    SetForegroundWindow(hwnd);
    let selected = TrackPopupMenu(
        menu,
        TPM_RIGHTBUTTON | TPM_RETURNCMD,
        point.x,
        point.y,
        0,
        hwnd,
        ptr::null(),
    );
    DestroyMenu(menu);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    if selected as usize == ID_PASTE_LAST {
        paste_last_result(hwnd, target);
    } else if selected != 0 {
        tray_command(hwnd, selected as usize);
    }
}

/// 메뉴 항목에 보여 줄 결과의 앞부분. `&`는 메뉴에서 단축키 표시로 읽히므로 두 번 쓴다.
fn last_result_label(text: &str) -> String {
    let line = text.split_whitespace().collect::<Vec<_>>().join(" ");
    let mut preview: String = line.chars().take(24).collect();
    if line.chars().count() > 24 {
        preview.push('…');
    }
    format!(
        "다시 붙여넣기: \u{201C}{}\u{201D}",
        preview.replace('&', "&&")
    )
}

/// 붙여넣을 수 있는 다른 앱의 창이면 기억해 둔다. Givoice 자신의 창과
/// 작업 표시줄·바탕 화면 같은 셸 창은 붙여넣을 곳이 아니라서 건너뛴다.
unsafe fn remember_target(hwnd: HWND) {
    if hwnd.is_null() {
        return;
    }
    let mut process = 0;
    GetWindowThreadProcessId(hwnd, &mut process);
    if process == GetCurrentProcessId() {
        return;
    }
    let mut class = [0u16; 64];
    let length = GetClassNameW(hwnd, class.as_mut_ptr(), class.len() as i32);
    let class = String::from_utf16_lossy(&class[..length.max(0) as usize]);
    if matches!(
        class.as_str(),
        "Shell_TrayWnd"
            | "Shell_SecondaryTrayWnd"
            | "NotifyIconOverflowWindow"
            | "TopLevelWindowForOverflowXamlIsland"
            | "Progman"
            | "WorkerW"
    ) {
        return;
    }
    LAST_TARGET.store(hwnd as isize, Ordering::Relaxed);
}

unsafe extern "system" fn foreground_changed(
    _hook: HWINEVENTHOOK,
    _event: u32,
    hwnd: HWND,
    _object: i32,
    _child: i32,
    _thread: u32,
    _time: u32,
) {
    remember_target(hwnd);
}

/// 메뉴를 띄우느라 가져온 포커스를 원래 창에 돌려준 뒤 마지막 결과를 다시 붙여넣는다.
/// 첫 붙여넣기 때 Enter만 제자리에 들어갔을 수 있어, 두 번 전송되지 않도록 자동 Enter는 붙이지 않는다.
unsafe fn paste_last_result(hwnd: HWND, target: HWND) {
    let Some(text) = app(hwnd).last_result.clone() else {
        return;
    };
    crate::debug_log::log(|| {
        format!(
            "last result paste requested characters={}",
            text.chars().count()
        )
    });
    if !target.is_null() && IsWindow(target) != 0 {
        if SetForegroundWindow(target) == 0 {
            crate::debug_log::log(|| "paste focus request rejected".into());
        }
    }
    queue_paste(hwnd, &text, false);
    if app(hwnd).paste_scheduled {
        return;
    }
    // 포커스가 원래 창으로 옮겨 간 뒤에 첫 조각을 보낸다.
    if SetTimer(hwnd, PASTE_TIMER, 150, None) == 0 {
        crate::debug_log::log(|| "paste failed stage=focus_timer".into());
        app(hwnd).paste_steps.clear();
        set_status(hwnd, "붙여넣기 실패: 다음 붙여넣기를 예약할 수 없습니다");
        return;
    }
    app(hwnd).paste_scheduled = true;
}

unsafe fn tray_command(hwnd: HWND, command: usize) {
    match command {
        ID_SETTINGS => show_settings(hwnd),
        ID_LOG => open_log(hwnd),
        ID_RESTART => {
            match givoice_updater::launcher().and_then(|exe| std::process::Command::new(exe).spawn()) {
                Ok(_) => {
                    DestroyWindow(hwnd);
                }
                Err(error) => set_status(hwnd, &format!("재실행 실패: {error}")),
            }
        }
        ID_EXIT => {
            DestroyWindow(hwnd);
        }
        _ => {}
    }
}

unsafe fn write_wide<const N: usize>(buffer: &mut [u16; N], text: &str) {
    buffer.fill(0);
    for (slot, character) in buffer.iter_mut().take(N - 1).zip(text.encode_utf16()) {
        *slot = character;
    }
}

unsafe fn set_status(hwnd: HWND, status: &str) {
    let state = app(hwnd);
    state.status = status.into();
    state.tray.hIcon = if state.recording.is_some() {
        state.icons.recording
    } else if state.transcribing() {
        state.icons.transcribing
    } else {
        state.icons.idle
    };
    write_wide(&mut state.tray.szTip, &format!("Givoice · {status}"));
    Shell_NotifyIconW(NIM_MODIFY, &state.tray);
}

unsafe fn active_overlay(hwnd: HWND, state: overlay::State) {
    app(hwnd).overlay_expires = None;
    let current = app(hwnd);
    overlay::set_position(current.overlay, &current.settings.overlay_position);
    overlay::show(current.overlay, state);
    SetTimer(hwnd, 1, if current.bubble_input { 16 } else { 50 }, None);
}

unsafe fn update_recording_elapsed(hwnd: HWND) {
    let Some(started) = app(hwnd).recording_started_at else {
        return;
    };
    let seconds = started.elapsed().as_secs();
    if app(hwnd).recording_seconds_shown == Some(seconds) {
        return;
    }
    app(hwnd).recording_seconds_shown = Some(seconds);
    set_status(
        hwnd,
        &format!(
            "녹음 중 ({:02}:{:02}) · Esc 취소",
            seconds / 60,
            seconds % 60
        ),
    );
    let warning = app(hwnd).recording_deadline.is_some_and(|deadline| {
        deadline.saturating_duration_since(Instant::now()) <= Duration::from_secs(60)
    });
    overlay::update_recording_time(app(hwnd).overlay, seconds, warning);
}

unsafe fn transient_overlay(hwnd: HWND, state: overlay::State) {
    overlay::set_position(app(hwnd).overlay, &app(hwnd).settings.overlay_position);
    app(hwnd).overlay_expires = Some(Instant::now() + Duration::from_millis(2500));
    overlay::show(app(hwnd).overlay, state);
    SetTimer(hwnd, 1, 50, None);
}

unsafe fn hide_overlay(hwnd: HWND) {
    KillTimer(hwnd, 1);
    app(hwnd).overlay_expires = None;
    overlay::hide(app(hwnd).overlay);
}

fn shortcut_mask(values: &[String]) -> u16 {
    values.iter().fold(0, |mask, value| {
        let key = shortcut_key(value);
        mask | SHORTCUTS.iter().position(|item| item.2 == key).map(|i| 1u16 << i).unwrap_or(0)
    })
}
fn recording_key_enabled(key: u32) -> bool {
    SHORTCUTS.iter().position(|item| item.2 as u32 == key)
        .is_some_and(|i| TARGET_KEYS.load(Ordering::Relaxed) & (1 << i) != 0)
}
fn shortcut_caption(values: &[String]) -> String {
    SHORTCUTS.iter().filter(|item| values.iter().any(|value| shortcut_key(value) == item.2))
        .map(|item| item.1).collect::<Vec<_>>().join(", ")
}
unsafe fn choose_shortcuts(hwnd: HWND) {
    let menu = CreatePopupMenu();
    let values = dialog_state(hwnd).shortcut_values.clone();
    for (i, (code, title, _)) in SHORTCUTS.iter().enumerate() {
        let checked = values.iter().any(|value| shortcut_key(value) == shortcut_key(code));
        AppendMenuW(menu, MF_STRING | if checked { MF_CHECKED } else { MF_UNCHECKED }, i + 1, wide(title).as_ptr());
    }
    let mut rect: RECT = mem::zeroed();
    GetWindowRect(dialog_state(hwnd).shortcut, &mut rect);
    let selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, rect.left, rect.bottom, 0, hwnd, ptr::null()) as usize;
    DestroyMenu(menu);
    if let Some((code, _, vk)) = selected.checked_sub(1).and_then(|i| SHORTCUTS.get(i)) {
        let state = dialog_state(hwnd);
        let present = state.shortcut_values.iter().any(|value| shortcut_key(value) == *vk);
        if present && state.shortcut_values.len() > 1 {
            state.shortcut_values.retain(|value| shortcut_key(value) != *vk);
        } else if !present { state.shortcut_values.push((*code).into()); }
        SetWindowTextW(state.shortcut, wide(&shortcut_caption(&state.shortcut_values)).as_ptr());
    }
}

fn shortcut_key(value: &str) -> u16 {
    if value == "right_option" {
        return VK_RMENU;
    }
    if value == "left_option" {
        return VK_LMENU;
    }
    SHORTCUTS
        .iter()
        .find(|item| item.0 == value)
        .map(|item| item.2)
        .unwrap_or(VK_RMENU)
}

/// 녹음 키를 이보다 오래 누르고 있으면 떼는 순간 녹음을 끝낸다. 더 짧으면 다시 누를 때까지 녹음한다.
const HOLD_TO_TALK_THRESHOLD: Duration = Duration::from_secs(1);

unsafe fn handle_key(hwnd: HWND, key: u32, down: bool) {
    handle_key_inner(hwnd, key, down);
    refresh_escape_capture(hwnd);
}

unsafe fn handle_key_inner(hwnd: HWND, key: u32, down: bool) {
    crate::debug_log::log(|| {
        format!(
            "handle_key key={key} down={down} recording={} transcribing={} pressed={}",
            app(hwnd).recording.is_some(),
            app(hwnd).transcribing(),
            app(hwnd).pressed
        )
    });
    if key == VK_ESCAPE as u32 && down {
        if app(hwnd).recording.is_some() || app(hwnd).transcribing() || app(hwnd).continue_turn {
            cancel(hwnd);
        }
        return;
    }
    if key == VK_SPACE as u32 {
        if down && app(hwnd).recording.is_some() && app(hwnd).toggle_recording {
            app(hwnd).continue_turn = true;
            stop(hwnd, false);
        }
        return;
    }
    if !recording_key_enabled(key) && app(hwnd).held_trigger != Some(key) {
        return;
    }
    if !accept_trigger_event(&mut app(hwnd).held_trigger, key, down) { return; }
    if down {
        if app(hwnd).pressed {
            return;
        }
        app(hwnd).pressed = true;
        app(hwnd).held_trigger = Some(key);
        HELD_TRIGGER.store(key as u16, Ordering::Relaxed);
        app(hwnd).continue_turn = false;
        app(hwnd).restart_after_paste = false;
        // 앞선 녹음을 변환하는 중이어도 새 녹음은 바로 받는다.
        if app(hwnd).recording.is_none() {
            start(hwnd);
            if app(hwnd).recording.is_some() {
                app(hwnd).press_started_recording_at = Some(Instant::now());
            }
        } else {
            stop(hwnd, false);
        }
    } else {
        if !app(hwnd).pressed {
            return;
        }
        app(hwnd).pressed = false;
        app(hwnd).held_trigger = None;
        HELD_TRIGGER.store(0, Ordering::Relaxed);
        // 짧게 눌렀다 떼면 다시 누를 때까지 녹음하고, 오래 누르고 있었으면 떼는 순간 끝낸다.
        let held_since = app(hwnd).press_started_recording_at.take();
        if app(hwnd).recording.is_some()
            && held_since.is_some_and(|at| at.elapsed() >= HOLD_TO_TALK_THRESHOLD)
        {
            stop(hwnd, false);
        } else if held_since.is_some() && app(hwnd).recording.is_some() {
            app(hwnd).toggle_recording = true;
        }
    }
}

unsafe fn start(hwnd: HWND) {
    start_with_sound(hwnd, true);
}

unsafe fn show_caption(hwnd: HWND, raw: Option<String>) {
    let current = app(hwnd);
    if let Some(text) = raw { current.live_caption = text; }
    let text = current.caption_edit.apply(current.live_caption.trim_end_matches("...").trim_end());
    CAPTION_ACTIVE.store(!text.is_empty() && current.recording.is_some() &&
        current.settings.overlay_position != overlay::HIDDEN_POSITION, Ordering::Relaxed);
    let sure = if text.starts_with(&current.live_confirmed) { current.live_confirmed.len() } else { 0 };
    overlay::set_words(current.overlay, &text, sure);
}

unsafe fn type_live(hwnd: HWND) {
    // Also while the trigger is held: hold-to-talk is exactly when words should
    // appear. `Typing::update` itself refuses while Ctrl, Alt or Win is down.
    // A turn that began while an earlier result was pending starts typing now.
    if !app(hwnd).bubble_input && !app(hwnd).cursor_input { return; }
    if app(hwnd).cursor_input && app(hwnd).live.is_some() && app(hwnd).recording.is_some() && app(hwnd).typing.is_none()
        && !app(hwnd).transcribing() && !app(hwnd).paste_scheduled
    {
        app(hwnd).typing = Some(crate::typing::Typing::new(GIVOICE_INPUT_MARKER));
    }
    let confirmed = app(hwnd).live.as_ref().and_then(|live| live.confirmed());
    let changed = confirmed.is_some();
    if let Some(text) = confirmed { app(hwnd).live_confirmed = text; }
    let raw = app(hwnd).live.as_ref().and_then(|live| live.partial());
    if app(hwnd).bubble_input {
        if changed || raw.is_some() { show_caption(hwnd, raw); }
        return;
    }
    let Some(raw) = raw else { return };
    let heard = transcriber::clean_text(raw.strip_suffix("...").unwrap_or(&raw));
    let text = app(hwnd).settings.replace_text(&heard, false);
    // Key tokens and line breaks are only sent with the finished result.
    if text.is_empty() || text.contains('[') || text.contains('\n') {
        return;
    }
    if let Some(typing) = app(hwnd).typing.as_mut() {
        typing.update(&text);
        if typing.rejected() {
            app(hwnd).cursor_input = false;
            if app(hwnd).settings.live_input != "auto" { return; }
            app(hwnd).bubble_input = true;
            overlay::set_position(app(hwnd).overlay, &app(hwnd).settings.overlay_position);
            SetTimer(hwnd, 1, 16, None);
            show_caption(hwnd, Some(raw));
        }
    }
}

/// Cancelling also removes what was already typed.
fn erase(typing: Option<crate::typing::Typing>) {
    if let Some(mut typing) = typing {
        if typing.usable() {
            typing.rewind("");
        }
    }
}

unsafe fn start_with_sound(hwnd: HWND, play_start_sound: bool) {
    app(hwnd).toggle_recording = false;
    crate::debug_log::log(|| "recording start requested".into());
    if app(hwnd).limit_sound_playing.load(Ordering::SeqCst) {
        crate::debug_log::log(|| "recording blocked reason=limit_sound".into());
        set_status(hwnd, "종료음 재생 중");
        return;
    }
    if app(hwnd).settings.transcription_engine == Engine::System {
        if let Err(error) = crate::system_speech::check(&app(hwnd).settings.language) {
            crate::debug_log::log(|| "recording blocked reason=system_speech_setup".into());
            set_status(hwnd, "시스템 음성 인식 설정 필요");
            info(hwnd, &error);
            return;
        }
    } else if app(hwnd).settings.api_key.is_empty() {
        crate::debug_log::log(|| "recording blocked reason=missing_api_key".into());
        set_status(hwnd, "API 설정 필요");
        transient_overlay(hwnd, overlay::State::ApiSetupRequired);
        return;
    }
    // Start feedback before microphone/device setup and overlay work. Neither
    // should delay the cue, and playback must not block microphone capture.
    app(hwnd).generation += 1;
    let volume = if play_start_sound { app(hwnd).settings.recording_start_sound_volume } else { 0 };
    if volume > 0 { play_recording_cue(hwnd, Cue::Start); }
    let settings = &app(hwnd).settings;
    // A failed connection falls back to sending the recording.
    let live = settings.live_model().map(|model| {
        givoice_realtime::Live::start(givoice_realtime::Config {
            model: model.to_owned(),
            key: settings.api_key.clone(),
            language: settings.language.clone(),
            keyterms: settings.keyterms.join("\n"),
            no_verbatim: settings.no_verbatim,
        })
    });
    match Recording::start(live.as_ref().map(|session| session.input())) {
        Ok(recording) => {
            // An earlier result still on its way would land in the middle of this one.
            let mode = &app(hwnd).settings.live_input;
            let cursor = live.is_some() && mode != "bubble" && !crate::typing::Typing::prefers_bubble();
            let bubble = live.is_some() && !cursor && mode != "direct";
            app(hwnd).cursor_input = cursor;
            app(hwnd).bubble_input = bubble;
            app(hwnd).live_confirmed.clear();
            app(hwnd).live_caption.clear();
            app(hwnd).caption_edit = Default::default();
            app(hwnd).typing = (cursor && !app(hwnd).transcribing() && !app(hwnd).paste_scheduled)
                .then(|| crate::typing::Typing::new(GIVOICE_INPUT_MARKER));
            app(hwnd).live = live;
            app(hwnd).recording = Some(recording);
            app(hwnd).recording_started_at = Some(Instant::now());
            app(hwnd).recording_deadline = Some(
                Instant::now()
                    + Duration::from_secs(
                        u64::from(app(hwnd).settings.recording_time_limit_minutes) * 60,
                    ),
            );
            app(hwnd).recording_seconds_shown = None;
            active_overlay(hwnd, overlay::State::Recording);
            update_recording_elapsed(hwnd);
            if !app(hwnd).chime_pending && app(hwnd).settings.mute_during_recording {
                app(hwnd).mute_before = mute::mute();
                crate::debug_log::log(|| {
                    format!("recording mute result={:?}", app(hwnd).mute_before)
                });
            }
        }
        Err(error) => {
            crate::debug_log::log(|| format!("recording start failed: {error}"));
            set_status(hwnd, &format!("마이크 오류: {error}"));
            app(hwnd).overlay_expires = Some(Instant::now() + Duration::from_secs(5));
            let message = if error == "마이크를 찾을 수 없습니다" {
                "입력 마이크 없음"
            } else {
                "마이크 연결/설정 확인"
            };
            overlay::show_message(app(hwnd).overlay, message);
            SetTimer(hwnd, 1, 50, None);
        }
    }
}

unsafe fn play_recording_cue(hwnd: HWND, cue: Cue) {
    let volume = app(hwnd).settings.recording_start_sound_volume;
    if volume == 0 { return; }
    app(hwnd).chime_generation += 1;
    app(hwnd).chime_pending = true;
    app(hwnd).chime.play(cue, volume, hwnd, CHIME_FINISHED_MESSAGE, app(hwnd).chime_generation);
}

unsafe fn play_recording_limit_sound(hwnd: HWND) {
    let playing = app(hwnd).limit_sound_playing.clone();
    playing.store(true, Ordering::SeqCst);
    std::thread::spawn(move || {
        let sound = include_bytes!("../../../assets/recording-limit.wav");
        unsafe {
            PlaySoundW(
                sound.as_ptr().cast(),
                ptr::null_mut(),
                SND_MEMORY | SND_NODEFAULT | SND_SYNC,
            );
        }
        playing.store(false, Ordering::SeqCst);
    });
}


unsafe fn stop(hwnd: HWND, limit_reached: bool) {
    CAPTION_ACTIVE.store(false, Ordering::Relaxed);
    crate::debug_log::log(|| "recording stop requested".into());
    let Some(recording) = app(hwnd).recording.take() else {
        crate::debug_log::log(|| "recording stop ignored reason=no_recording".into());
        return;
    };
    app(hwnd).recording_started_at = None;
    app(hwnd).recording_deadline = None;
    app(hwnd).recording_seconds_shown = None;
    mute::restore(app(hwnd).mute_before.take());
    if !limit_reached && app(hwnd).continue_turn { play_recording_cue(hwnd, Cue::Space); }
    let live = app(hwnd).live.take();
    let stopped = recording.stop();
    if limit_reached {
        play_recording_limit_sound(hwnd);
    } else if !app(hwnd).continue_turn {
        play_recording_cue(hwnd, Cue::Stop);
    }
    let (wav, upload) = match stopped {
        Ok(recorded) => recorded,
        Err(error) => {
            app(hwnd).continue_turn = false;
            crate::debug_log::log(|| format!("recording stop failed reason={error}"));
            set_status(hwnd, &format!("녹음 오류: {error}"));
            settle_overlay(hwnd);
            return;
        }
    };
    let bytes = match crate::audio::validate_wav(&wav) {
        Ok(bytes) => bytes,
        Err(reason) => {
            if reason == crate::audio::WavFailure::Empty {
                app(hwnd).restart_after_paste = app(hwnd).continue_turn;
                if let Err(error) = std::fs::remove_file(&wav) {
                    crate::debug_log::log(|| format!("empty wav cleanup failed kind={:?}", error.kind()));
                }
                set_status(hwnd, "녹음된 음성이 없습니다");
            } else {
                app(hwnd).continue_turn = false;
                set_status(hwnd, "녹음 파일을 확인할 수 없습니다");
            }
            if !maybe_start_next_turn(hwnd) { settle_overlay(hwnd); }
            return;
        }
    };
    crate::debug_log::log(|| {
        format!(
            "recording saved={} bytes={bytes}",
            wav.file_name().unwrap_or_default().to_string_lossy()
        )
    });
    let cancelled = Arc::new(AtomicBool::new(false));
    app(hwnd).next_job += 1;
    let job = app(hwnd).next_job;
    let typing = app(hwnd).typing.take();
    let caption_edit = std::mem::take(&mut app(hwnd).caption_edit);
    app(hwnd).jobs.push_back(Job {
        caption_edit,
        typing,
        id: job,
        submit: app(hwnd).continue_turn,
        generation: app(hwnd).generation,
        cancelled: cancelled.clone(),
        result: None,
    });
    let settings = app(hwnd).settings.clone();
    if limit_reached {
        set_status(hwnd, "시간 제한 도달 · 변환 중");
    } else {
        set_status(hwnd, &transcribing_status(hwnd));
    }
    active_overlay(hwnd, overlay::State::Transcribing);
    let root = hwnd as isize;
    std::thread::spawn(move || {
        // 녹음 원본은 전사 결과와 관계없이 로그 폴더에 남겨 둔다.
        crate::debug_log::log(|| format!("transcription started job={job} engine={:?}", settings.transcription_engine));
        let streamed = live.and_then(|session| {
            let speech = upload.as_ref().map(|stream| stream.speech_map()).unwrap_or_default();
            let text = session.finish_with_speech(speech, || cancelled.load(Ordering::Relaxed));
            crate::debug_log::log(|| format!("realtime finished job={job} ok={}", text.is_ok()));
            text.ok()
        });
        let result = match streamed {
            Some(text) => Ok(transcriber::clean_text(&text)),
            None => {
                let mut settings = settings.clone();
                settings.use_file_models();
                transcriber::transcribe(&wav, upload, &settings, &cancelled)
            }
        };
        crate::debug_log::log(|| {
            let outcome = match &result {
                _ if cancelled.load(Ordering::Relaxed) => "cancelled",
                Ok(text) if text.trim().is_empty() => "empty",
                Ok(_) => "ready",
                Err(_) => "failed",
            };
            format!("transcription finished job={job} outcome={outcome}")
        });
        let message = Box::into_raw(Box::new(ResultMessage { job, result }));
        unsafe {
            if PostMessageW(root as HWND, RESULT_MESSAGE, 0, message as isize) == 0 {
                crate::debug_log::log(|| format!("result dispatch failed job={job} os={:?}", std::io::Error::last_os_error().raw_os_error()));
                drop(Box::from_raw(message));
            }
        }
    });
}

fn transcribing_status_text(pending: usize) -> String {
    if pending > 1 {
        format!("변환 중 ({pending}건) · Esc 취소")
    } else {
        "변환 중 · Esc 취소".into()
    }
}

unsafe fn transcribing_status(hwnd: HWND) -> String {
    transcribing_status_text(app(hwnd).jobs.len())
}

unsafe fn complete_job(hwnd: HWND, id: u64, result: Result<String, String>) {
    // 취소된 작업은 목록에서 이미 빠져 있다.
    let settings = app(hwnd).settings.clone();
    let Some(job) = app(hwnd).jobs.iter_mut().find(|job| job.id == id) else {
        return;
    };
    // Show the finished text right away; only finalizing it waits.
    if let (Ok(transcript), Some(typing)) = (&result, job.typing.as_mut()) {
        if !typing.is_empty() {
            let text = settings.apply_replacements(transcript);
            if !text.contains('[') && !text.contains('\n') {
                typing.update(&text);
            }
        }
    }
    let Some(job) = app(hwnd).jobs.iter_mut().find(|job| job.id == id) else {
        return;
    };
    job.result = Some(result.map(|raw| job.caption_edit.apply(&raw)));
    deliver_ready(hwnd);
}

unsafe fn deliver_ready(hwnd: HWND) {
    // 먼저 녹음한 것이 끝나기 전까지는 뒤의 결과를 붙여넣지 않고 기다린다.
    while app(hwnd)
        .jobs
        .front()
        .is_some_and(|job| {
            job.result.is_some()
        })
    {
        let job = app(hwnd).jobs.pop_front().unwrap();
        let resume = job.submit && job.generation == app(hwnd).generation && app(hwnd).continue_turn;
        crate::debug_log::log(|| format!("result delivery job={}", job.id));
        deliver(hwnd, job.result.unwrap(), job.typing, resume);
    }
    maybe_start_next_turn(hwnd);
    refresh_escape_capture(hwnd);
    if app(hwnd).recording.is_some() {
        return;
    }
    if app(hwnd).transcribing() {
        set_status(hwnd, &transcribing_status(hwnd));
    } else if app(hwnd).continue_turn && app(hwnd).paste_scheduled {
        active_overlay(hwnd, overlay::State::Transcribing);
    } else if !show_pending_failure(hwnd) {
        hide_overlay(hwnd);
    }
}

unsafe fn deliver(hwnd: HWND, result: Result<String, String>, typing: Option<crate::typing::Typing>, resume: bool) {
    match result {
        // 치환 규칙은 붙여넣기 직전, 전사 결과에 마지막으로 적용한다.
        Ok(transcript) => {
            let text = app(hwnd).settings.apply_replacements(&transcript);
            if text.trim().is_empty() {
                if resume { app(hwnd).restart_after_paste = true; }
                crate::debug_log::log(|| format!("empty text after_replacements={}", !transcript.trim().is_empty()));
                set_status(hwnd, "인식된 음성이 없습니다");
                return;
            }
            crate::debug_log::log(|| {
                format!(
                    "transcription completed characters={}",
                    text.chars().count()
                )
            });
            app(hwnd).last_result = Some(text.clone());
            let mut remaining = text.as_str();
            let rest;
            if let Some(mut typing) = typing.filter(|typing| !typing.is_empty()) {
                if !typing.usable() {
                    app(hwnd).continue_turn = false;
                    app(hwnd).restart_after_paste = false;
                    set_status(hwnd, "입력 중 다른 조작이 있어 보류 · 트레이에서 마지막 결과를 붙여넣으세요");
                    return;
                }
                rest = typing.remaining(&text);
                // Everything was already sent by the user.
                if rest.is_empty() {
                    if resume { app(hwnd).restart_after_paste = true; }
                    set_status(hwnd, "완료");
                    return;
                }
                remaining = typing.rewind(&rest);
            }
            if resume { app(hwnd).restart_after_paste = true; }
            match paste(hwnd, remaining, app(hwnd).settings.auto_send) {
                Ok(()) => set_status(hwnd, "완료"),
                Err(error) => {
                    app(hwnd).continue_turn = false;
                    app(hwnd).restart_after_paste = false;
                    discard_paste(hwnd);
                    crate::debug_log::log(|| format!("paste failed reason={error}"));
                    set_status(hwnd, &format!("붙여넣기 실패: {error}"));
                }
            }
        }
        Err(error) => {
            if resume { app(hwnd).continue_turn = false; }
            crate::debug_log::log(|| "transcription failure delivered".into());
            app(hwnd).pending_failure = Some(error);
        }
    }
}

/// 녹음 중이거나 앞선 결과를 기다리느라 미뤄 둔 실패를 이제 알린다.
unsafe fn show_pending_failure(hwnd: HWND) -> bool {
    let Some(error) = app(hwnd).pending_failure.take() else {
        return false;
    };
    set_status(hwnd, &error);
    transient_overlay(hwnd, overlay::State::Failed);
    true
}

/// 녹음이 끝났는데 전사로 넘기지 못했을 때, 남은 상태에 맞게 위젯을 맞춘다.
unsafe fn settle_overlay(hwnd: HWND) {
    if app(hwnd).transcribing() {
        active_overlay(hwnd, overlay::State::Transcribing);
    } else if !show_pending_failure(hwnd) {
        hide_overlay(hwnd);
    }
}

/// Esc는 지금 위젯에 보이는 것을 취소한다. 녹음 중이면 그 녹음만 버리고 앞서
/// 끝낸 녹음의 변환은 이어 간다. 변환만 남았다면 변환을 모두 취소한다.
unsafe fn cancel(hwnd: HWND) {
    CAPTION_ACTIVE.store(false, Ordering::Relaxed);
    let cancelling_turn = app(hwnd).continue_turn;
    app(hwnd).continue_turn = false;
    app(hwnd).restart_after_paste = false;
    if cancelling_turn {
        discard_paste(hwnd);
    }
    crate::debug_log::log(|| {
        format!(
            "cancel requested recording={} pending={}; restoring audio",
            app(hwnd).recording.is_some(),
            app(hwnd).jobs.len()
        )
    });
    if app(hwnd).recording.is_some() {
        app(hwnd).generation += 1;
        app(hwnd).recording = None;
        app(hwnd).live = None;
        erase(app(hwnd).typing.take());
        app(hwnd).recording_started_at = None;
        app(hwnd).recording_deadline = None;
        app(hwnd).recording_seconds_shown = None;
        mute::restore(app(hwnd).mute_before.take());
    } else {
        for job in app(hwnd).jobs.drain(..).rev() {
            erase(job.typing);
            job.cancelled.store(true, Ordering::Relaxed);
        }
        app(hwnd).pending_failure = None;
    }
    if app(hwnd).transcribing() {
        set_status(
            hwnd,
            &format!("녹음 취소됨 · {}", transcribing_status(hwnd)),
        );
        active_overlay(hwnd, overlay::State::Transcribing);
        return;
    }
    if show_pending_failure(hwnd) {
        return;
    }
    set_status(hwnd, "취소됨");
    transient_overlay(hwnd, overlay::State::Cancelled);
}

/// 붙여넣기 한 번을 이루는 동작 하나. 물리 키처럼 잠깐 눌렀다 떼야 받아들이는
/// 앱이 있어서 누르기와 떼기를 나눠 둔다.
enum PasteStep {
    Text(String),
    Wait(u32),
    KeyDown(Vec<u16>),
    KeyUp(Vec<u16>),
}

impl PasteStep {
    /// 다음 동작까지 기다릴 시간(ms).
    fn delay(&self) -> u32 {
        match self {
            Self::Text(_) => 40,
            Self::Wait(milliseconds) => *milliseconds,
            Self::KeyDown(_) => 40,
            Self::KeyUp(_) => 120,
        }
    }
}

/// 결과가 연달아 나와도 앞선 붙여넣기가 끝난 뒤에 이어 붙이도록 줄을 세운다.
unsafe fn paste(hwnd: HWND, text: &str, auto_send: bool) -> Result<(), String> {
    queue_paste(hwnd, text, auto_send);
    if app(hwnd).paste_scheduled {
        return Ok(());
    }
    run_paste_step(hwnd)
}

unsafe fn queue_paste(hwnd: HWND, text: &str, auto_send: bool) {
    let steps = &mut app(hwnd).paste_steps;
    for segment in keys::segments(text) {
        match segment {
            keys::Segment::Text(value) => {
                steps.push_back(PasteStep::Text(value));
                // Let keyboard hooks and the editor process each transition before
                // the next one. A batch can release Ctrl before a hook replays V.
                steps.push_back(PasteStep::KeyDown(vec![VK_CONTROL]));
                steps.push_back(PasteStep::KeyDown(vec![b'V' as u16]));
                steps.push_back(PasteStep::KeyUp(vec![b'V' as u16]));
                steps.push_back(PasteStep::KeyUp(vec![VK_CONTROL]));
            }
            keys::Segment::Key { down, up } => {
                steps.push_back(PasteStep::KeyDown(down));
                steps.push_back(PasteStep::KeyUp(up));
            }
        }
    }
    // 자동 전송은 편집기가 붙여넣은 내용을 반영할 시간을 조금 더 준다.
    if auto_send {
        steps.push_back(PasteStep::Wait(300));
        steps.push_back(PasteStep::KeyDown(vec![VK_RETURN]));
        steps.push_back(PasteStep::KeyUp(vec![VK_RETURN]));
    }
}

unsafe fn discard_paste(hwnd: HWND) {
    KillTimer(hwnd, PASTE_TIMER);
    app(hwnd).paste_steps.clear();
    let held = mem::take(&mut app(hwnd).paste_held);
    send_keys(&held.into_iter().rev().map(|key| (key, true)).collect::<Vec<_>>());
    app(hwnd).paste_scheduled = false;
}

unsafe fn maybe_start_next_turn(hwnd: HWND) -> bool {
    if !app(hwnd).continue_turn || !app(hwnd).restart_after_paste || app(hwnd).paste_scheduled
        || !app(hwnd).paste_steps.is_empty() || app(hwnd).transcribing() || app(hwnd).recording.is_some() {
        return false;
    }
    app(hwnd).continue_turn = false;
    app(hwnd).restart_after_paste = false;
    start_with_sound(hwnd, false);
    app(hwnd).toggle_recording = true;
    refresh_escape_capture(hwnd);
    true
}

unsafe fn run_paste_step(hwnd: HWND) -> Result<(), String> {
    app(hwnd).paste_scheduled = false;
    // 녹음 단축키를 누르고 있는 동안 키를 보내면 그 수식키가 섞여 들어간다.
    // 누른 채로 대기 중인 붙여넣기 키는 떼는 것까지 마저 보낸다.
    let delay = if (app(hwnd).pressed || SUBMIT_DOWN_CAPTURED.load(Ordering::Relaxed))
        && app(hwnd).paste_held.is_empty() {
        if app(hwnd).paste_steps.is_empty() {
            return Ok(());
        }
        50
    } else {
        let Some(step) = app(hwnd).paste_steps.pop_front() else {
            crate::debug_log::log(|| "paste input queue drained".into());
            maybe_start_next_turn(hwnd);
            return Ok(());
        };
        match &step {
            PasteStep::Text(value) => paste_text(hwnd, value)?,
            PasteStep::Wait(_) => {}
            PasteStep::KeyDown(codes) => {
                app(hwnd).paste_held.extend(codes.iter().copied());
                let events: Vec<(u16, bool)> = codes.iter().map(|code| (*code, false)).collect();
                if !send_keys(&events) { return Err("키 입력 전달 실패".into()); }
            }
            PasteStep::KeyUp(codes) => {
                let events: Vec<(u16, bool)> = codes.iter().map(|code| (*code, true)).collect();
                if !send_keys(&events) { return Err("키 입력 전달 실패".into()); }
                app(hwnd).paste_held.retain(|key| !codes.contains(key));
            }
        }
        step.delay()
    };
    // 붙여넣기를 비동기로 반영하는 편집기가 있어, 다음 조각 전에 잠시 기다린다.
    // 마지막 조각 뒤에도 기다려야 다음 결과가 클립보드를 너무 일찍 덮어쓰지 않는다.
    if SetTimer(hwnd, PASTE_TIMER, delay, None) == 0 {
        app(hwnd).paste_steps.clear();
        return Err("다음 붙여넣기를 예약할 수 없습니다".into());
    }
    app(hwnd).paste_scheduled = true;
    Ok(())
}

fn clipboard_failure(stage: &str) {
    let os = std::io::Error::last_os_error().raw_os_error();
    crate::debug_log::log(|| format!("paste failed stage={stage} os={os:?}"));
}

unsafe fn paste_text(hwnd: HWND, text: &str) -> Result<(), String> {
    if OpenClipboard(hwnd) == 0 {
        clipboard_failure("OpenClipboard");
        return Err("클립보드를 열 수 없습니다".into());
    }
    let outcome = (|| {
        if EmptyClipboard() == 0 {
            clipboard_failure("EmptyClipboard");
            return Err("클립보드를 비울 수 없습니다".to_string());
        }
        let chars = wide(text);
        let bytes = chars.len() * mem::size_of::<u16>();
        let memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if memory.is_null() {
            clipboard_failure("GlobalAlloc");
            return Err("클립보드 메모리가 부족합니다".into());
        }
        let destination = GlobalLock(memory) as *mut u16;
        if destination.is_null() {
            clipboard_failure("GlobalLock");
            GlobalFree(memory);
            return Err("클립보드 메모리를 열 수 없습니다".into());
        }
        ptr::copy_nonoverlapping(chars.as_ptr(), destination, chars.len());
        GlobalUnlock(memory);
        if SetClipboardData(13, memory).is_null() {
            clipboard_failure("SetClipboardData");
            GlobalFree(memory);
            return Err("클립보드에 텍스트를 넣을 수 없습니다".into());
        }
        Ok(())
    })();
    if CloseClipboard() == 0 {
        clipboard_failure("CloseClipboard");
        if outcome.is_ok() { return Err("클립보드를 닫을 수 없습니다".into()); }
    }
    outcome
}

#[test]
pub(crate) fn partial_or_rejected_input_fails() {
    assert!(!input_count_ok(2, 0, Some(5)));
    assert!(!input_count_ok(2, 1, None));
    assert!(input_count_ok(2, 2, None));
}

fn input_count_ok(requested: u32, sent: u32, os: Option<i32>) -> bool {
    if requested == sent { return true; }
    crate::debug_log::log(|| format!("input failed stage=SendInput requested={requested} sent={sent} os={os:?}"));
    false
}

unsafe fn send_keys(keys: &[(u16, bool)]) -> bool {
    if keys.is_empty() { return true; }
    let inputs: Vec<INPUT> = keys
        .iter()
        .map(|(key, up)| INPUT {
            r#type: INPUT_KEYBOARD,
            Anonymous: INPUT_0 {
                ki: KEYBDINPUT {
                    wVk: *key,
                    wScan: 0,
                    dwFlags: if *up { KEYEVENTF_KEYUP } else { 0 },
                    time: 0,
                    dwExtraInfo: GIVOICE_INPUT_MARKER,
                },
            },
        })
        .collect();
    windows_sys::Win32::Foundation::SetLastError(0);
    let sent = SendInput(
        inputs.len() as u32,
        inputs.as_ptr(),
        mem::size_of::<INPUT>() as i32,
    );
    input_count_ok(inputs.len() as u32, sent, std::io::Error::last_os_error().raw_os_error())
}

/// 설정 창의 "사용법" 버튼이 띄우는 안내. 메시지 상자는 줄바꿈을 CRLF로 받는다.
fn replacement_help() -> String {
    [
        "선호 단어 · 사람 이름이나 제품명을 한 줄에 하나씩 적으세요.",
        "인식 서비스에 힌트로 보내며 표기가 보장되지는 않습니다.",
        "",
        "치환 단어 · 문장 안에서도 왼쪽 단어를 오른쪽 표기로 바꿉니다.",
        "예를 들어 지보이스를 Givoice로 등록하면 지보이스 실행도 Givoice 실행으로 바뀝니다.",
        "대소문자를 구분하고 등록 순서대로 적용합니다. 오른쪽을 비우면 해당 단어를 지웁니다.",
        "",
        "명령어 치환 · 발화 전체를 비교합니다. 기본 100%는 정확히 일치해야 합니다.",
        "왼쪽에 클리어, clear를 쓰고 오른쪽에 /clear를 쓰세요.",
        "유사도를 낮추면 오타도 허용합니다. 한글은 자모로 비교합니다.",
        "왼쪽의 여러 표현은 쉼표로 구분합니다. 대소문자와 문장부호는 무시합니다.",
        "가장 비슷한 명령어를 적용하고 동점이면 먼저 등록한 것을 씁니다.",
        "",
        "■ 키 입력 넣기",
        "",
        "바꿀 말에 대괄호로 키 이름을 적으면, 그 자리에서 실제로 그 키를 누릅니다.",
        "",
        "        전송해줘 => [enter]",
        "        검색창 => [ctrl+k]",
        "        목록으로 => 첫째[enter]둘째[enter]셋째",
        "",
        "쓸 수 있는 키",
        "        {keys}",
        "",
        "조합키",
        "        ctrl, alt, shift, win 을 +로 이어 씁니다. 예) [ctrl+shift+p]",
        "",
        "· 대소문자와 공백은 따지지 않습니다. [Ctrl + K], [ctrl-k], [Page Up] 모두 됩니다.",
        "· a~z, 0~9은 조합키와 같이 쓸 때만 키로 봅니다. [k]는 그냥 글자로 붙습니다.",
        "· 모르는 이름이면 키로 보지 않고 대괄호째 그대로 붙여넣습니다.",
        "· 키를 섞으면 조각마다 잠깐 기다렸다 이어서 붙이므로, 길면 조금 느립니다.",
    ]
    .join("\r\n")
    .replace("{keys}", keys::KEY_NAMES)
}

unsafe fn info(owner: HWND, message: &str) {
    MessageBoxW(
        owner,
        wide(message).as_ptr(),
        wide("Givoice").as_ptr(),
        MB_OK | MB_ICONINFORMATION,
    );
}

unsafe fn open_api_key_page(owner: HWND, url: &str) {
    let result = ShellExecuteW(
        owner,
        wide("open").as_ptr(),
        wide(url).as_ptr(),
        ptr::null(),
        ptr::null(),
        SW_SHOWNORMAL,
    );
    if result as isize <= 32 {
        info(owner, "API 키 페이지를 열지 못했습니다.");
    }
}

unsafe fn open_log(owner: HWND) {
    if crate::debug_log::ensure_file().is_err() {
        info(owner, "로그 폴더를 만들 수 없습니다.");
        return;
    }
    crate::debug_log::log(|| "log folder opened by user".into());
    if std::process::Command::new("explorer.exe")
        .arg(crate::debug_log::directory())
        .spawn()
        .is_err()
    {
        info(owner, "로그 폴더를 열 수 없습니다.");
    }
}

unsafe fn show_settings(root: HWND) {
    let current = app(root).dialog;
    if !current.is_null() && IsWindow(current) != 0 {
        ShowWindow(current, SW_SHOW);
        SetForegroundWindow(current);
        return;
    }
    let instance = GetModuleHandleW(ptr::null());
    let dialog = CreateWindowExW(
        WS_EX_CONTROLPARENT,
        wide("GivoiceNativeSettings").as_ptr(),
        wide("Givoice 설정").as_ptr(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        560,
        480,
        root,
        ptr::null_mut(),
        instance,
        ptr::null(),
    );
    if dialog.is_null() {
        set_status(root, "설정 창을 열 수 없습니다");
        return;
    }
    let settings = app(root).settings.clone();
    let mut saved_keys = settings.api_keys.clone();
    if let Some(provider) = settings.provider() {
        saved_keys.insert(provider.code().into(), settings.api_key.clone());
    }
    let mut claimed = Vec::new();
    let tabs = control(dialog, "SysTabControl32", "", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 8, -34, 528, 30, ID_TABS);
    for (index, title) in ["API 키·모델", "권한", "입력", "단어·치환", "오류 신고"].iter().enumerate() {
        let mut title = wide(title);
        let mut item: TCITEMW = mem::zeroed();
        item.mask = TCIF_TEXT;
        item.pszText = title.as_mut_ptr();
        SendMessageW(tabs, TCM_INSERTITEMW, index, &item as *const TCITEMW as LPARAM);
    }
    claimed.push(tabs);
    let pages: [HWND; 5] = std::array::from_fn(|index| {
        CreateWindowExW(
            WS_EX_CONTROLPARENT,
            wide("GivoiceSettingsPage").as_ptr(),
            ptr::null(),
            WS_CHILD | if index == 0 { WS_VISIBLE } else { 0 },
            0,
            40,
            548,
            340,
            dialog,
            ptr::null_mut(),
            instance,
            ptr::null(),
        )
    });
    claimed.extend(pages);
    // `top` below is the position inside a page; control() adds 40.
    let label = |text: &str, top: i32| {
        control(
            dialog,
            "STATIC",
            text,
            WS_CHILD | WS_VISIBLE,
            18,
            top - 40,
            145,
            24,
            0,
        )
    };
    let api_label = label("API 키", 48);
    let engine = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32,
        165,
        -28,
        365,
        160,
        ID_ENGINE,
    );
    label("음성 인식 엔진", 14);
    for (_, title) in ENGINES {
        SendMessageW(engine, CB_ADDSTRING, 0, wide(title).as_ptr() as isize);
    }
    let initial = if settings.transcription_engine == Engine::Auto {
        match settings.provider() {
            Some(Provider::ElevenLabs) => Engine::ElevenLabs,
            Some(Provider::Groq) => Engine::Groq,
            _ => Engine::OpenAi,
        }
    } else {
        settings.transcription_engine
    };
    SendMessageW(
        engine,
        CB_SETCURSEL,
        ENGINES
            .iter()
            .position(|(value, _)| *value == initial)
            .unwrap_or(0),
        0,
    );
    let api_key = control(
        dialog,
        "EDIT",
        "",
        WS_CHILD | WS_VISIBLE | WS_BORDER | WS_TABSTOP | ES_MULTILINE as u32 | ES_AUTOVSCROLL as u32,
        165,
        6,
        365,
        96,
        ID_API_KEY,
    );
    let key_button = control(
        dialog,
        "BUTTON",
        "키 생성 ↗",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON as u32,
        18,
        36,
        90,
        26,
        ID_ELEVENLABS_KEY,
    );
    let model_label = label("전사 모델", 154);
    let model = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32 | WS_VSCROLL,
        165,
        112,
        265,
        260,
        ID_MODEL,
    );
    let refresh = control(
        dialog,
        "BUTTON",
        "새로고침",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON as u32,
        440,
        112,
        90,
        28,
        ID_REFRESH,
    );
    let model_hint = control(
        dialog,
        "STATIC",
        "",
        WS_CHILD | WS_VISIBLE,
        165,
        142,
        365,
        22,
        0,
    );
    let system_hint = control(dialog, "STATIC", "", WS_CHILD, 18, 6, 410, 116, 213);
    label("인식 언어", 210);
    let language = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32 | WS_VSCROLL,
        165,
        168,
        365,
        280,
        ID_LANGUAGE,
    );
    let options = language_options(&settings.language);
    for (_, title) in &options {
        SendMessageW(language, CB_ADDSTRING, 0, wide(title).as_ptr() as isize);
    }
    let language_index = options
        .iter()
        .position(|(code, _)| code == &settings.language)
        .unwrap_or(0);
    SendMessageW(language, CB_SETCURSEL, language_index, 0);
    let language_codes = options.into_iter().map(|(code, _)| code).collect();
    claim(dialog, pages[0], &mut claimed);
    control(dialog, "STATIC",
        "마이크 접근이 꺼져 있으면 녹음할 수 없습니다. 단축키와 자동 입력에는 별도 권한이 없지만, 관리자 권한으로 실행한 앱에는 입력되지 않을 수 있습니다.",
        WS_CHILD | WS_VISIBLE, 18, -26, 500, 56, 0);
    control(dialog, "BUTTON", "마이크 권한 설정 열기", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON as u32,
        18, 40, 220, 30, ID_MICROPHONE_PRIVACY);
    claim(dialog, pages[1], &mut claimed);
    label("녹음 단축키", 14);
    let shortcut_values = settings.recording_shortcuts();
    let shortcut = control(dialog, "BUTTON", &shortcut_caption(&shortcut_values),
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON as u32, 165, -28, 365, 27, ID_SHORTCUTS);
    label("녹음 시간 제한", 52);
    let recording_time_limit = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32 | WS_VSCROLL,
        165,
        10,
        365,
        120,
        0,
    );
    for minutes in [10, 20, 30, 60] {
        SendMessageW(
            recording_time_limit,
            CB_ADDSTRING,
            0,
            wide(&format!("{minutes}분")).as_ptr() as isize,
        );
    }
    let selected_limit = [10, 20, 30, 60]
        .iter()
        .position(|minutes| *minutes == settings.recording_time_limit_minutes)
        .unwrap_or(2);
    SendMessageW(recording_time_limit, CB_SETCURSEL, selected_limit, 0);
    claim(dialog, pages[2], &mut claimed);
    label("로그·녹음 보존", 166);
    let log_retention = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32 | WS_VSCROLL,
        165,
        124,
        365,
        120,
        0,
    );
    for (_, title) in settings::LOG_RETENTION_OPTIONS {
        SendMessageW(
            log_retention,
            CB_ADDSTRING,
            0,
            wide(title).as_ptr() as isize,
        );
    }
    let selected_retention = settings::LOG_RETENTION_OPTIONS
        .iter()
        .position(|(hours, _)| *hours == settings.log_retention_hours)
        .unwrap_or(2);
    SendMessageW(log_retention, CB_SETCURSEL, selected_retention, 0);
    control(dialog, "STATIC",
        "문제 상황을 적어 support@gitools.net 으로 보내 주세요. 필요하면 로그 폴더의 debug.log를 첨부하세요. 녹음 파일에는 목소리가 담겨 있습니다.",
        WS_CHILD | WS_VISIBLE, 18, -26, 500, 56, 0);
    control(dialog, "BUTTON", "메일 작성", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON as u32,
        18, 40, 220, 30, ID_REPORT_MAIL);
    control(dialog, "BUTTON", "로그·녹음 폴더 열기", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON as u32,
        18, 78, 220, 30, ID_REPORT_LOGS);
    claim(dialog, pages[4], &mut claimed);
    label("녹음 위젯 위치", 90);
    let overlay_position = control(
        dialog,
        "COMBOBOX",
        "",
        WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST as u32 | WS_VSCROLL,
        165,
        48,
        365,
        225,
        0,
    );
    for (_, title) in overlay::POSITIONS {
        SendMessageW(
            overlay_position,
            CB_ADDSTRING,
            0,
            wide(title).as_ptr() as isize,
        );
    }
    let selected_position = overlay::POSITIONS
        .iter()
        .position(|(code, _)| *code == settings.overlay_position)
        .or_else(|| {
            overlay::POSITIONS
                .iter()
                .position(|(code, _)| *code == overlay::DEFAULT_POSITION)
        })
        .unwrap_or(0);
    SendMessageW(overlay_position, CB_SETCURSEL, selected_position, 0);
    let word_list_style = WS_CHILD
        | WS_VISIBLE
        | WS_BORDER
        | WS_VSCROLL
        | ES_MULTILINE as u32
        | ES_AUTOVSCROLL as u32;
    claim(dialog, pages[2], &mut claimed);
    label("선호 단어 (인식 힌트)", 16);
    let keyterms = control(
        dialog,
        "EDIT",
        &settings.keyterms.join("\r\n"),
        word_list_style,
        165,
        -26,
        365,
        90,
        0,
    );
    label("단어 및 명령어", 122);
    let visible = WS_CHILD | WS_VISIBLE | WS_TABSTOP;
    let button = visible | BS_PUSHBUTTON as u32;
    let combo = visible | CBS_DROPDOWNLIST as u32 | WS_VSCROLL;
    let edit = visible | WS_BORDER | ES_AUTOHSCROLL as u32;
    let rule_list = control(dialog, "COMBOBOX", "", combo, 165, 80, 235, 180, ID_RULE_LIST);
    control(dialog, "BUTTON", "+ 추가", button, 405, 80, 60, 24, ID_RULE_ADD);
    control(dialog, "BUTTON", "삭제", button, 470, 80, 60, 24, ID_RULE_REMOVE);
    let rule_kind = control(dialog, "COMBOBOX", "", combo, 18, 112, 134, 100, 0);
    for title in ["치환 단어", "명령어 치환"] {
        SendMessageW(rule_kind, CB_ADDSTRING, 0, wide(title).as_ptr() as isize);
    }
    control(dialog, "BUTTON", "사용법", button, 18, 141, 134, 24, ID_REPLACEMENT_HELP);
    for (title, x) in [("말할 표현", 165), ("입력할 내용", 351)] {
        control(dialog, "STATIC", title, WS_CHILD | WS_VISIBLE, x, 111, 179, 22, 0);
    }
    let rule_left = control(dialog, "EDIT", "", edit, 165, 135, 179, 26, 0);
    let rule_right = control(dialog, "EDIT", "", edit, 351, 135, 179, 26, 0);
    let rules = settings.replacements.iter().filter_map(|line| settings::Rule::parse(line)).collect();
    label("명령어 유사도", 224);
    let similarity = control(dialog, "COMBOBOX", "", combo, 165, 180, 130, 230, 0);
    for percent in (1..=100).rev() {
        SendMessageW(similarity, CB_ADDSTRING, 0, wide(&format!("{percent}%")).as_ptr() as isize);
    }
    SendMessageW(similarity, CB_SETCURSEL, usize::from(100 - settings.command_similarity), 0);
    claim(dialog, pages[3], &mut claimed);
    let no_verbatim = control(
        dialog,
        "BUTTON",
        "군더더기 말 제거 (ElevenLabs)",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX as u32,
        165,
        204,
        365,
        25,
        0,
    );
    SendMessageW(
        no_verbatim,
        BM_SETCHECK,
        usize::from(settings.no_verbatim),
        0,
    );
    claim(dialog, pages[0], &mut claimed);
    let mute = control(
        dialog,
        "BUTTON",
        "녹음 중 시스템 소리 음소거",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX as u32,
        165,
        128,
        365,
        25,
        0,
    );
    SendMessageW(
        mute,
        BM_SETCHECK,
        usize::from(settings.mute_during_recording),
        0,
    );
    let auto_send = control(
        dialog,
        "BUTTON",
        "붙여넣은 뒤 Enter 입력",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX as u32,
        165,
        160,
        365,
        25,
        0,
    );
    SendMessageW(auto_send, BM_SETCHECK, usize::from(settings.auto_send), 0);
    let login_start = control(
        dialog,
        "BUTTON",
        "로그인 시 자동 실행",
        WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX as u32,
        165,
        192,
        365,
        25,
        0,
    );
    label("실시간 입력", 274);
    let live_input = control(dialog, "COMBOBOX", "", combo, 165, 230, 365, 130, 0);
    for name in ["항상 버블로 표시", "커서 입력이 안 될 때 버블로 표시", "가능할 때만 커서에 입력"] {
        SendMessageW(live_input, CB_ADDSTRING, 0, wide(name).as_ptr() as isize);
    }
    let mode = match settings.live_input.as_str() { "bubble" => 0, "auto" => 1, _ => 2 };
    SendMessageW(live_input, CB_SETCURSEL, mode, 0);
    SendMessageW(login_start, BM_SETCHECK, usize::from(login_item::enabled()), 0);
    label("녹음 효과음", 128);
    let recording_start_sound_volume = control(
        dialog,
        "msctls_trackbar32",
        "",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_NOTICKS,
        165,
        84,
        300,
        36,
        0,
    );
    SendMessageW(recording_start_sound_volume, TBM_SETRANGEMIN, 0, 0);
    SendMessageW(recording_start_sound_volume, TBM_SETRANGEMAX, 0, 200);
    SendMessageW(
        recording_start_sound_volume,
        TBM_SETPOS,
        1,
        settings.recording_start_sound_volume as isize,
    );
    let recording_start_sound_value = control(
        dialog,
        "STATIC",
        &format!("{}%", settings.recording_start_sound_volume),
        WS_CHILD | WS_VISIBLE,
        475,
        88,
        55,
        25,
        0,
    );
    claim(dialog, pages[2], &mut claimed);
    control(
        dialog,
        "STATIC",
        "API 키는 이 컴퓨터의 사용자 설정에 저장됩니다.",
        WS_CHILD | WS_VISIBLE,
        165,
        252,
        365,
        26,
        0,
    );
    claim(dialog, pages[0], &mut claimed);
    control(
        dialog,
        "BUTTON",
        "저장",
        WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON as u32,
        348,
        350,
        85,
        32,
        ID_SAVE,
    );
    control(
        dialog,
        "BUTTON",
        "취소",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON as u32,
        445,
        350,
        85,
        32,
        ID_CANCEL,
    );
    let state = Box::new(Dialog {
        root,
        engine,
        key_button,
        api_keys: saved_keys,
        changing_engine: false,
        api_key,
        key_drafts: HashMap::new(),
        model,
        model_hint,
        api_label,
        model_label,
        system_hint,
        system_ready: false,
        refresh,
        shown_provider: None,
        openai_model: settings.openai_model,
        elevenlabs_model: settings.elevenlabs_model,
        groq_model: settings.groq_model,
        request_id: 0,
        pending_key: None,
        language,
        language_codes,
        shortcut,
        shortcut_values,
        recording_time_limit,
        log_retention,
        overlay_position,
        keyterms,
        rule_list,
        rule_kind,
        rule_left,
        rule_right,
        rule_index: 0,
        rules,
        no_verbatim,
        mute,
        recording_start_sound_volume,
        recording_start_sound_value,
        similarity,
        live_input,
        auto_send,
        login_start,
        tabs,
        pages,
    });
    SetWindowLongPtrW(dialog, GWLP_USERDATA, Box::into_raw(state) as isize);
    app(root).dialog = dialog;
    show_rule(dialog_state(dialog));
    update_provider(dialog);
    cached_or_refresh_models(dialog);
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);
}

/// Moves the controls created since the last call into `page`.
unsafe fn claim(dialog: HWND, page: HWND, claimed: &mut Vec<HWND>) {
    let mut child = GetWindow(dialog, GW_CHILD);
    let mut fresh = Vec::new();
    while !child.is_null() {
        if !claimed.contains(&child) {
            fresh.push(child);
        }
        child = GetWindow(child, GW_HWNDNEXT);
    }
    for control in fresh {
        SetParent(control, page);
        claimed.push(control);
    }
}

/// A page only holds controls; what they report goes to the dialog.
unsafe extern "system" fn page_proc(hwnd: HWND, message: u32, wparam: WPARAM, lparam: LPARAM) -> LRESULT {
    match message {
        WM_COMMAND | WM_HSCROLL => SendMessageW(GetParent(hwnd), message, wparam, lparam),
        _ => DefWindowProcW(hwnd, message, wparam, lparam),
    }
}

unsafe fn control(
    parent: HWND,
    class: &str,
    title: &str,
    style: u32,
    x: i32,
    y: i32,
    width: i32,
    height: i32,
    id: usize,
) -> HWND {
    let hwnd = CreateWindowExW(
        0,
        wide(class).as_ptr(),
        wide(title).as_ptr(),
        style,
        x,
        y + 40,
        width,
        height,
        parent,
        id as HMENU,
        GetModuleHandleW(ptr::null()),
        ptr::null(),
    );
    if !hwnd.is_null() {
        let font = GetStockObject(DEFAULT_GUI_FONT);
        SendMessageW(hwnd, WM_SETFONT, font as usize, 1);
    }
    hwnd
}

unsafe fn dialog_state(hwnd: HWND) -> &'static mut Dialog {
    &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Dialog)
}

unsafe fn text(hwnd: HWND) -> String {
    let length = GetWindowTextLengthW(hwnd);
    let mut buffer = vec![0u16; length as usize + 1];
    let actual = GetWindowTextW(hwnd, buffer.as_mut_ptr(), buffer.len() as i32);
    String::from_utf16_lossy(&buffer[..actual as usize])
}

fn provider(key: &str) -> Option<Provider> {
    Provider::from_api_key(key)
}

unsafe fn selected_model(hwnd: HWND) -> String {
    let index = SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
    if index < 0 {
        return String::new();
    }
    let length = SendMessageW(hwnd, CB_GETLBTEXTLEN, index as usize, 0);
    if length < 0 {
        return String::new();
    }
    let mut buffer = vec![0u16; length as usize + 1];
    SendMessageW(
        hwnd,
        CB_GETLBTEXT,
        index as usize,
        buffer.as_mut_ptr() as isize,
    );
    String::from_utf16_lossy(&buffer[..length as usize])
}

fn live_models(provider: Option<Provider>) -> &'static [&'static str] {
    match provider {
        Some(Provider::OpenAi) => &[givoice_realtime::OPENAI],
        Some(Provider::ElevenLabs) => &givoice_realtime::SCRIBE,
        _ => &[],
    }
}

unsafe fn display_models(hwnd: HWND, models: &[String], preserve: bool) {
    let controls = dialog_state(hwnd);
    // The catalog lists file models; realtime ones are added here.
    let mut models = models.to_vec();
    models.retain(|id| !live_models(controls.shown_provider).contains(&id.as_str()));
    for &id in live_models(controls.shown_provider) {
        models.push(id.to_owned());
    }
    let previous = selected_model(controls.model);
    SendMessageW(controls.model, CB_RESETCONTENT, 0, 0);
    if preserve && !previous.is_empty() && !models.contains(&previous) {
        SendMessageW(
            controls.model,
            CB_ADDSTRING,
            0,
            wide(&previous).as_ptr() as isize,
        );
    }
    for name in &models {
        SendMessageW(
            controls.model,
            CB_ADDSTRING,
            0,
            wide(name).as_ptr() as isize,
        );
    }
    let selected = if !previous.is_empty() && (preserve || models.contains(&previous)) {
        SendMessageW(
            controls.model,
            CB_FINDSTRINGEXACT,
            usize::MAX,
            wide(&previous).as_ptr() as isize,
        )
    } else {
        0
    };
    SendMessageW(controls.model, CB_SETCURSEL, selected.max(0) as usize, 0);
    SetWindowTextW(
        controls.model_hint,
        wide(&format!("전사 모델 {}개", models.len())).as_ptr(),
    );
    model_changed(hwnd);
}

unsafe fn cached_or_refresh_models(hwnd: HWND) {
    update_provider(hwnd);
    if selected_engine(hwnd) == Engine::System {
        check_system(hwnd);
        return;
    }
    let controls = dialog_state(hwnd);
    let key = current_key(controls).to_owned();
    if provider(&key) != controls.shown_provider {
        SetWindowTextW(
            controls.model_hint,
            wide("선택한 엔진의 API 키를 입력해 주세요.").as_ptr(),
        );
        return;
    }
    let cached = app(controls.root).model_cache.get(&key).cloned();
    if let Some(models) = cached {
        controls.pending_key = None;
        EnableWindow(controls.refresh, 1);
        display_models(hwnd, &models, true);
    } else if controls.pending_key.as_deref() != Some(key.as_str()) {
        refresh_models(hwnd, true);
    }
}

unsafe fn update_model_controls(dialog: HWND) {
    let state = dialog_state(dialog);
    let model = selected_model(state.model);
    let enabled = state.shown_provider == Some(Provider::ElevenLabs)
        && Settings::supports_no_verbatim(model.as_str());
    EnableWindow(state.no_verbatim, i32::from(enabled));
    EnableWindow(state.live_input, i32::from(live_models(state.shown_provider).contains(&model.as_str())));
}

unsafe fn model_changed(dialog: HWND) {
    let state = dialog_state(dialog);
    let selected = selected_model(state.model);
    let notice = "실시간 전사 · 입력 탭에서 표시 방식을 선택하세요";
    if live_models(state.shown_provider).contains(&selected.as_str()) {
        SetWindowTextW(state.model_hint, wide(notice).as_ptr());
    } else if text(state.model_hint) == notice {
        SetWindowTextW(state.model_hint, wide("").as_ptr());
    }
    if selected.is_empty() {
        update_model_controls(dialog);
        return;
    }
    match state.shown_provider {
        Some(Provider::OpenAi) => state.openai_model = selected,
        Some(Provider::ElevenLabs) => state.elevenlabs_model = selected,
        Some(Provider::Groq) => state.groq_model = selected,
        None => {}
    }
    update_model_controls(dialog);
}

fn masked_api_key(key: &str) -> String {
    let length = key.chars().count();
    key.chars()
        .enumerate()
        .map(|(i, ch)| if length > 20 && (i < 10 || i >= length - 10) { ch } else { '*' })
        .collect()
}

#[test]
fn key_preview_preserves_length_and_masks_short_keys() {
    assert_eq!(masked_api_key(""), "");
    assert_eq!(masked_api_key("0123456789abcdefghij"), "*".repeat(20));
    assert_eq!(masked_api_key("0123456789ABCabcdefghij"), "0123456789***abcdefghij");
    let key = format!("{}{}{}", "a".repeat(10), "b".repeat(144), "c".repeat(10));
    assert_eq!(masked_api_key(&key), key.replace('b', "*"));
}

fn key_display(saved: &str, draft: Option<&str>, focused: bool) -> String {
    match draft {
        Some(value) => value.to_owned(),
        None if focused => String::new(),
        None => masked_api_key(saved),
    }
}

#[test]
fn saved_key_never_enters_the_editor() {
    let saved = "0123456789ABCabcdefghij";
    assert_eq!(key_display(saved, None, false), "0123456789***abcdefghij");
    assert_eq!(key_display(saved, None, true), "");
    for focused in [true, false] {
        assert_eq!(key_display(saved, Some("replacement"), focused), "replacement");
        assert_eq!(key_display(saved, Some(""), focused), "");
    }
}

fn current_key(state: &Dialog) -> &str {
    state.shown_provider
        .and_then(|p| state.key_drafts.get(p.code()).or_else(|| state.api_keys.get(p.code())))
        .map(String::as_str)
        .unwrap_or_default()
}

unsafe fn render_key(state: &mut Dialog, focused: bool) {
    let displayed = state.shown_provider.map(|p| {
        let saved = state.api_keys.get(p.code()).map(String::as_str).unwrap_or_default();
        let draft = state.key_drafts.get(p.code()).map(String::as_str);
        key_display(saved, draft, focused)
    }).unwrap_or_default();
    state.changing_engine = true;
    SetWindowTextW(state.api_key, wide(&displayed).as_ptr());
    state.changing_engine = false;
}

unsafe fn update_provider(dialog: HWND) {
    let state = dialog_state(dialog);
    let next = selected_engine(dialog).provider("");
    if state.shown_provider != next {
        if state.shown_provider.is_some() {
            let selected = selected_model(state.model);
            if !selected.is_empty() {
                match state.shown_provider {
                    Some(Provider::OpenAi) => state.openai_model = selected,
                    Some(Provider::ElevenLabs) => state.elevenlabs_model = selected,
                    Some(Provider::Groq) => state.groq_model = selected,
                    None => {}
                }
            }
        }
        state.shown_provider = next;
        render_key(state, false);
        SendMessageW(state.model, CB_RESETCONTENT, 0, 0);
        let saved = match next {
            Some(Provider::OpenAi) => &state.openai_model,
            Some(Provider::ElevenLabs) => &state.elevenlabs_model,
            Some(Provider::Groq) => &state.groq_model,
            None => "",
        };
        if !saved.is_empty() {
            SendMessageW(state.model, CB_ADDSTRING, 0, wide(saved).as_ptr() as isize);
            SendMessageW(state.model, CB_SETCURSEL, 0, 0);
        }
        if next == Some(Provider::ElevenLabs) {
            for &name in transcriber::SCRIBE_MODELS {
                if name != saved {
                    SendMessageW(state.model, CB_ADDSTRING, 0, wide(name).as_ptr() as isize);
                }
            }
        }
        for &name in live_models(next) {
            if name != saved {
                SendMessageW(state.model, CB_ADDSTRING, 0, wide(name).as_ptr() as isize);
            }
        }
    }
    EnableWindow(state.model, i32::from(next.is_some()));
    EnableWindow(state.api_key, i32::from(next.is_some()));
    EnableWindow(state.keyterms, i32::from(next.is_some()));
    for control in [
        state.api_label,
        state.api_key,
        state.model_label,
        state.model,
        state.model_hint,
    ] {
        ShowWindow(control, if next.is_some() { SW_SHOW } else { SW_HIDE });
    }
    ShowWindow(
        state.system_hint,
        if next.is_none() { SW_SHOW } else { SW_HIDE },
    );
    EnableWindow(
        GetDlgItem(dialog, ID_SAVE as i32),
        i32::from(next.is_some() || state.system_ready),
    );
    EnableWindow(state.refresh, 1);
    SetWindowTextW(
        state.key_button,
        wide(if next.is_some() {
            "키 생성 ↗"
        } else {
            "언어 설정"
        })
        .as_ptr(),
    );
    SetWindowTextW(
        state.refresh,
        wide(if next.is_some() {
            "새로고침"
        } else {
            "다시 확인"
        })
        .as_ptr(),
    );
    update_model_controls(dialog);
}

unsafe fn selected_engine(dialog: HWND) -> Engine {
    ENGINES
        .get(SendMessageW(dialog_state(dialog).engine, CB_GETCURSEL, 0, 0) as usize)
        .map(|(engine, _)| *engine)
        .unwrap_or(Engine::OpenAi)
}

unsafe fn check_system(dialog: HWND) {
    let state = dialog_state(dialog);
    state.request_id = NEXT_REQUEST.fetch_add(1, Ordering::Relaxed);
    state.pending_key = None;
    state.system_ready = false;
    EnableWindow(GetDlgItem(dialog, ID_SAVE as i32), 0);
    let request_id = state.request_id;
    let language = state
        .language_codes
        .get(SendMessageW(state.language, CB_GETCURSEL, 0, 0) as usize)
        .cloned()
        .unwrap_or_else(|| "ko".into());
    SetWindowTextW(
        state.system_hint,
        wide("시스템 음성 인식 준비 상태 확인 중…").as_ptr(),
    );
    EnableWindow(state.refresh, 0);
    let root = state.root as isize;
    std::thread::spawn(move || {
        let message = Box::into_raw(Box::new(SystemStatusMessage {
            request_id,
            result: crate::system_speech::check(&language),
        }));
        unsafe {
            if PostMessageW(root as HWND, SYSTEM_STATUS_MESSAGE, 0, message as isize) == 0 {
                drop(Box::from_raw(message));
            }
        }
    });
}

unsafe extern "system" fn dialog_proc(
    hwnd: HWND,
    message: u32,
    wparam: WPARAM,
    lparam: LPARAM,
) -> LRESULT {
    if GetWindowLongPtrW(hwnd, GWLP_USERDATA) == 0 {
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    match message {
        WM_NOTIFY => {
            let header = &*(lparam as *const NMHDR);
            if header.idFrom == ID_TABS && header.code == TCN_SELCHANGE {
                let dialog = dialog_state(hwnd);
                let selected = SendMessageW(dialog.tabs, TCM_GETCURSEL, 0, 0);
                for (index, page) in dialog.pages.iter().enumerate() {
                    ShowWindow(*page, if index as isize == selected { SW_SHOW } else { SW_HIDE });
                }
            }
            0
        }
        WM_HSCROLL => {
            let dialog = dialog_state(hwnd);
            if lparam as HWND == dialog.recording_start_sound_volume {
                let volume = SendMessageW(
                    dialog.recording_start_sound_volume,
                    TRACKBAR_GET_POSITION,
                    0,
                    0,
                )
                .clamp(0, 200);
                SetWindowTextW(
                    dialog.recording_start_sound_value,
                    wide(&format!("{volume}%")).as_ptr(),
                );
                // 드래그 중에는 숫자만 바꾸고, 손을 떼거나 키보드로 옮긴 뒤 그 볼륨으로 들려준다.
                if loword(wparam) == TRACKBAR_END_TRACK && volume > 0 {
                    let volume = volume as u16;
                    std::thread::spawn(move || {
                        let sound = Cue::Start.sound(volume);
                        unsafe {
                            PlaySoundW(
                                sound.as_ptr().cast(),
                                ptr::null_mut(),
                                SND_MEMORY | SND_NODEFAULT | SND_SYNC,
                            );
                        }
                    });
                }
            }
            0
        }
        WM_COMMAND => {
            match loword(wparam) {
                ID_SAVE => save_dialog(hwnd),
                ID_SHORTCUTS => choose_shortcuts(hwnd),
                ID_MICROPHONE_PRIVACY => open_api_key_page(hwnd, "ms-settings:privacy-microphone"),
                ID_REPORT_MAIL => {
                    open_api_key_page(hwnd, "mailto:support@gitools.net?subject=%5Bgivoice%20windows%5D%20report")
                }
                ID_REPORT_LOGS => open_log(hwnd),
                ID_CANCEL => {
                    DestroyWindow(hwnd);
                }
                ID_REFRESH => {
                    if selected_engine(hwnd) == Engine::System {
                        check_system(hwnd);
                    } else {
                        refresh_models(hwnd, false);
                    }
                }
                ID_ELEVENLABS_KEY => {
                    let url = match selected_engine(hwnd) {
                        Engine::System => "ms-settings:regionlanguage",
                        Engine::ElevenLabs => "https://elevenlabs.io/app/developers/api-keys",
                        Engine::Groq => "https://console.groq.com/keys",
                        _ => "https://platform.openai.com/api-keys",
                    };
                    open_api_key_page(hwnd, url);
                }
                ID_ENGINE if (wparam >> 16) == CBN_SELCHANGE as usize => {
                    KillTimer(hwnd, 2);
                    dialog_state(hwnd).request_id = NEXT_REQUEST.fetch_add(1, Ordering::Relaxed);
                    dialog_state(hwnd).pending_key = None;
                    cached_or_refresh_models(hwnd);
                }
                ID_LANGUAGE if (wparam >> 16) == CBN_SELCHANGE as usize => {
                    if selected_engine(hwnd) == Engine::System {
                        check_system(hwnd);
                    }
                }
                ID_REPLACEMENT_HELP => info(hwnd, &replacement_help()),
                ID_RULE_LIST if (wparam >> 16) == CBN_SELCHANGE as usize => {
                    let state = dialog_state(hwnd);
                    let index = SendMessageW(state.rule_list, CB_GETCURSEL, 0, 0) as usize;
                    if index < state.rules.len() {
                        store_rule(state);
                        state.rule_index = index;
                        show_rule(state);
                    }
                }
                ID_RULE_ADD => {
                    let state = dialog_state(hwnd);
                    store_rule(state);
                    state.rule_index = state.rules.len();
                    state.rules.push(settings::Rule::default());
                    show_rule(state);
                }
                ID_RULE_REMOVE => {
                    let state = dialog_state(hwnd);
                    state.rules.remove(state.rule_index);
                    show_rule(state);
                }
                ID_API_KEY if (wparam >> 16) == EN_SETFOCUS as usize => {
                    let state = dialog_state(hwnd);
                    if state.shown_provider.is_some_and(|p| !state.key_drafts.contains_key(p.code())) {
                        render_key(state, true);
                    }
                }
                ID_API_KEY if (wparam >> 16) == EN_CHANGE as usize => {
                    let state = dialog_state(hwnd);
                    if state.changing_engine {
                        return 0;
                    }
                    if let Some(provider) = state.shown_provider {
                        state.key_drafts.insert(provider.code().into(), text(state.api_key).trim().into());
                    }
                    dialog_state(hwnd).request_id = NEXT_REQUEST.fetch_add(1, Ordering::Relaxed);
                    dialog_state(hwnd).pending_key = None;
                    update_provider(hwnd);
                    SetWindowTextW(
                        dialog_state(hwnd).model_hint,
                        wide("API 키 변경 후 새로고침을 눌러 주세요.").as_ptr(),
                    );
                    KillTimer(hwnd, 2);
                    SetTimer(hwnd, 2, 500, None);
                }
                ID_API_KEY if (wparam >> 16) == EN_KILLFOCUS as usize => {
                    let state = dialog_state(hwnd);
                    if state.shown_provider.is_some_and(|p| !state.key_drafts.contains_key(p.code())) {
                        render_key(state, false);
                    }
                    cached_or_refresh_models(hwnd)
                }
                ID_MODEL if (wparam >> 16) == CBN_SELCHANGE as usize => model_changed(hwnd),
                _ => {}
            }
            0
        }
        WM_TIMER if wparam == 2 => {
            KillTimer(hwnd, 2);
            cached_or_refresh_models(hwnd);
            0
        }
        WM_CLOSE => {
            DestroyWindow(hwnd);
            0
        }
        WM_DESTROY => {
            KillTimer(hwnd, 2);
            let dialog = Box::from_raw(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Dialog);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if GetWindowLongPtrW(dialog.root, GWLP_USERDATA) != 0 {
                app(dialog.root).dialog = ptr::null_mut();
            }
            0
        }
        _ => DefWindowProcW(hwnd, message, wparam, lparam),
    }
}

unsafe fn store_rule(state: &mut Dialog) {
    state.rules[state.rule_index] = settings::Rule {
        from: text(state.rule_left).trim().to_owned(),
        to: text(state.rule_right).trim().to_owned(),
        command: SendMessageW(state.rule_kind, CB_GETCURSEL, 0, 0) == 1,
    };
}

unsafe fn show_rule(state: &mut Dialog) {
    if state.rules.is_empty() {
        state.rules.push(settings::Rule::default());
    }
    state.rule_index = state.rule_index.min(state.rules.len() - 1);
    SendMessageW(state.rule_list, CB_RESETCONTENT, 0, 0);
    for (i, rule) in state.rules.iter().enumerate() {
        let name = if rule.from.is_empty() { "새 규칙" } else { &rule.from };
        let title = format!("{}. {name}", i + 1);
        SendMessageW(state.rule_list, CB_ADDSTRING, 0, wide(&title).as_ptr() as isize);
    }
    let rule = &state.rules[state.rule_index];
    SendMessageW(state.rule_list, CB_SETCURSEL, state.rule_index, 0);
    SendMessageW(state.rule_kind, CB_SETCURSEL, usize::from(rule.command), 0);
    SetWindowTextW(state.rule_left, wide(&rule.from).as_ptr());
    SetWindowTextW(state.rule_right, wide(&rule.to).as_ptr());
}

unsafe fn save_dialog(hwnd: HWND) {
    if selected_engine(hwnd) == Engine::System && !dialog_state(hwnd).system_ready {
        check_system(hwnd);
        return;
    }
    model_changed(hwnd);
    let dialog = dialog_state(hwnd);
    let root = dialog.root;
    let mut updated = app(root).settings.clone();
    updated.transcription_engine = selected_engine(hwnd);
    if dialog.shown_provider.is_some() {
        updated.api_key = current_key(dialog).into();
    }
    updated.api_keys = dialog.api_keys.clone();
    updated.api_keys.extend(dialog.key_drafts.clone());
    updated.openai_model = dialog.openai_model.clone();
    updated.elevenlabs_model = dialog.elevenlabs_model.clone();
    updated.groq_model = dialog.groq_model.clone();
    updated.language = dialog
        .language_codes
        .get(SendMessageW(dialog.language, CB_GETCURSEL, 0, 0) as usize)
        .cloned()
        .unwrap_or_else(|| updated.language.clone());
    updated.shortcuts = dialog.shortcut_values.clone();
    updated.shortcut = updated.shortcuts.first().cloned().unwrap_or_else(|| updated.shortcut.clone());
    updated.recording_time_limit_minutes = [10, 20, 30, 60]
        .get(SendMessageW(dialog.recording_time_limit, CB_GETCURSEL, 0, 0) as usize)
        .copied()
        .unwrap_or(30);
    updated.log_retention_hours = settings::LOG_RETENTION_OPTIONS
        .get(SendMessageW(dialog.log_retention, CB_GETCURSEL, 0, 0) as usize)
        .map(|(hours, _)| *hours)
        .unwrap_or(updated.log_retention_hours);
    updated.overlay_position = overlay::POSITIONS
        .get(SendMessageW(dialog.overlay_position, CB_GETCURSEL, 0, 0) as usize)
        .map(|(code, _)| *code)
        .unwrap_or(overlay::DEFAULT_POSITION)
        .into();
    updated.keyterms = text(dialog.keyterms)
        .lines()
        .map(str::trim)
        .filter(|term| !term.is_empty())
        .take(100)
        .map(str::to_owned)
        .collect();
    store_rule(dialog);
    let rules = dialog.rules.iter().filter(|rule| !rule.from.is_empty() || !rule.to.is_empty());
    if rules.clone().any(|rule| rule.from.is_empty() || rule.from.contains("=>") || (rule.command && rule.to.is_empty())) {
        info(hwnd, "왼쪽 표현과 명령어의 입력 내용을 확인하세요.");
        return;
    }
    updated.replacements = rules.map(settings::Rule::encode).collect();
    updated.no_verbatim = SendMessageW(dialog.no_verbatim, BM_GETCHECK, 0, 0) == 1;
    updated.mute_during_recording = SendMessageW(dialog.mute, BM_GETCHECK, 0, 0) == 1;
    updated.recording_start_sound_volume = SendMessageW(
        dialog.recording_start_sound_volume,
        TRACKBAR_GET_POSITION,
        0,
        0,
    )
    .clamp(0, 200) as u16;
    updated.command_similarity = 100 - SendMessageW(dialog.similarity, CB_GETCURSEL, 0, 0).clamp(0, 99) as u8;
    updated.live_input = match SendMessageW(dialog.live_input, CB_GETCURSEL, 0, 0) {
        0 => "bubble", 1 => "auto", _ => "direct",
    }.into();
    updated.auto_send = SendMessageW(dialog.auto_send, BM_GETCHECK, 0, 0) == 1;
    match updated.save() {
        Ok(()) => {
            TARGET_KEY.store(shortcut_key(&updated.shortcut), Ordering::SeqCst);
            TARGET_KEYS.store(shortcut_mask(&updated.recording_shortcuts()), Ordering::SeqCst);
            overlay::set_position(app(root).overlay, &updated.overlay_position);
            crate::debug_log::set_retention(updated.log_retention_hours);
            app(root).settings = updated;
            app(root).pressed = false;
            app(root).press_started_recording_at = None;
            refresh_escape_capture(root);
            set_status(root, "설정 저장됨");
            let login_start = SendMessageW(dialog.login_start, BM_GETCHECK, 0, 0) == 1;
            if login_start != login_item::enabled() {
                if let Err(error) = login_item::set(login_start) {
                    info(hwnd, &format!("로그인 시 자동 실행을 바꾸지 못했습니다: {error}"));
                }
            }
            DestroyWindow(hwnd);
        }
        Err(error) => info(hwnd, &format!("설정을 저장하지 못했습니다: {error}")),
    }
}

unsafe fn refresh_models(hwnd: HWND, preserve: bool) {
    update_provider(hwnd);
    let dialog = dialog_state(hwnd);
    let mut settings = app(dialog.root).settings.clone();
    settings.api_key = current_key(dialog).into();
    settings.transcription_engine = selected_engine(hwnd);
    if provider(&settings.api_key) != dialog.shown_provider {
        SetWindowTextW(
            dialog.model_hint,
            wide("선택한 엔진의 API 키를 입력해 주세요.").as_ptr(),
        );
        return;
    }
    dialog.request_id = NEXT_REQUEST.fetch_add(1, Ordering::Relaxed);
    let request_id = dialog.request_id;
    let key = settings.api_key.clone();
    dialog.pending_key = Some(key.clone());
    SetWindowTextW(
        dialog.model_hint,
        wide("사용 가능한 전사 모델을 불러오는 중…").as_ptr(),
    );
    EnableWindow(dialog.refresh, 0);
    let root = dialog.root as isize;
    std::thread::spawn(move || {
        let result = transcriber::models(&settings);
        let message = Box::into_raw(Box::new(ModelsMessage {
            result,
            request_id,
            key,
            preserve,
        }));
        unsafe {
            if PostMessageW(root as HWND, MODELS_MESSAGE, 0, message as isize) == 0 {
                drop(Box::from_raw(message));
            }
        }
    });
}
