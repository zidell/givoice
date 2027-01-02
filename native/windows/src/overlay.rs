use std::{mem, ptr};
use windows_sys::Win32::{
    Foundation::{HWND, RECT},
    Graphics::Gdi::{
        BeginPaint, BitBlt, CreateCompatibleBitmap, CreateCompatibleDC, DeleteDC, GetDC, IntersectClipRect,
        ReleaseDC, RestoreDC, SaveDC, SetViewportOrgEx, SRCCOPY, CreateFontW, CreateSolidBrush, DeleteObject, Ellipse, EndPaint, FillRect, GetMonitorInfoW,
        GetStockObject, GetTextExtentPoint32W, InvalidateRect, MonitorFromPoint, RoundRect,
        SelectObject, SetBkMode, SetTextColor, TextOutW, DEFAULT_GUI_FONT, MONITORINFO,
        MONITOR_DEFAULTTONEAREST, NULL_PEN, PAINTSTRUCT, HDC,
    },
    UI::WindowsAndMessaging::{
        CreateWindowExW, DefWindowProcW, DestroyWindow, GetCursorPos, GetWindowLongPtrW,
        LoadCursorW, RegisterClassW, SetLayeredWindowAttributes, SetWindowLongPtrW, SetWindowPos,
        ShowWindow, GWLP_USERDATA, HWND_TOPMOST, IDC_ARROW, LWA_ALPHA, LWA_COLORKEY,
        SWP_NOACTIVATE, SW_HIDE, SW_SHOWNOACTIVATE, WM_DESTROY, WM_PAINT, WNDCLASSW, WS_EX_LAYERED,
        WS_EX_NOACTIVATE, WS_EX_TOOLWINDOW, WS_EX_TRANSPARENT, WS_POPUP,
    },
};

const WIDTH: i32 = 260;
const HEIGHT: i32 = 52;
const MARGIN: i32 = 40;
/// How far the widget widens around realtime words.
const WIDE: i32 = 570;
const WIDE_MINIMAL: i32 = 465;

/// The words being spoken, on one line. The widget only widens; once full, old
/// words slide out to the left.
#[derive(Default)]
struct Caption {
    text: Vec<u16>,
    /// Length of the part the service will not change any more.
    sure: usize,
    /// Text dropped from the front because it is long gone.
    skip: usize,
    reach: f32,
    reach_goal: f32,
}

impl Caption {
    /// One animation step for text now `length` pixels wide.
    fn advance(&mut self, length: f32) {
        self.reach_goal = self.reach_goal.max(length);
        self.reach += (self.reach_goal - self.reach) * 0.15;
    }
    /// Widget width and how far the words have slid, for the given padding.
    fn layout(&self, base: i32, max: i32, lead: i32, tail: i32) -> (i32, i32) {
        let width = base.max(lead + (self.reach.ceil() as i32).min(max - lead - tail) + tail);
        (width, (self.reach.round() as i32 - (width - lead - tail)).max(0))
    }
}

/// 설정에 저장되는 값과 설정 창에 표시할 이름.
pub const POSITIONS: [(&str, &str); 15] = [
    (HIDDEN_POSITION, "표시 안 함"),
    ("top_left", "기본 · 상단 왼쪽"),
    ("top_center", "기본 · 상단 중앙"),
    ("top_right", "기본 · 상단 오른쪽"),
    ("center", "기본 · 정중앙"),
    ("bottom_left", "기본 · 하단 왼쪽"),
    ("bottom_center", "기본 · 하단 중앙"),
    ("bottom_right", "기본 · 하단 오른쪽"),
    ("minimal_top_left", "미니멀 · 상단 왼쪽"),
    ("minimal_top_center", "미니멀 · 상단 중앙"),
    ("minimal_top_right", "미니멀 · 상단 오른쪽"),
    ("minimal_center", "미니멀 · 정중앙"),
    ("minimal_bottom_left", "미니멀 · 하단 왼쪽"),
    ("minimal_bottom_center", "미니멀 · 하단 중앙"),
    ("minimal_bottom_right", "미니멀 · 하단 오른쪽"),
];

pub const DEFAULT_POSITION: &str = "bottom_center";
/// 위젯을 아예 띄우지 않는 설정.
pub const HIDDEN_POSITION: &str = "hidden";

#[derive(Clone, Copy, PartialEq)]
pub struct Position(&'static str);

impl Position {
    pub fn parse(value: &str) -> Self {
        Self(
            POSITIONS
                .iter()
                .find(|(code, _)| *code == value)
                .map_or(DEFAULT_POSITION, |(code, _)| *code),
        )
    }

    fn caption_padding(self) -> (i32, i32) {
        if self.is_minimal() { (74, 12) } else { (40, 62) }
    }

    fn is_hidden(self) -> bool {
        self.0 == HIDDEN_POSITION
    }
    fn is_minimal(self) -> bool { self.0.starts_with("minimal_") }
    fn size(self) -> (i32, i32) { if self.is_minimal() { (69, 30) } else { (WIDTH, HEIGHT) } }
    fn widest(self) -> i32 { if self.is_minimal() { WIDE_MINIMAL } else { WIDE } }
    /// Left edge of a pill `width` wide inside the window, which always has room
    /// for the widest one: the pill grows from the widget's side of the screen.
    fn inset(self, width: i32) -> i32 {
        let spare = self.widest() - width;
        if self.0.ends_with("_left") { 0 } else if self.0.ends_with("_right") { spare } else { spare / 2 }
    }

    /// 작업 표시줄을 제외한 화면 영역(rcWork) 안에서 위젯이 놓일 왼쪽 위 좌표.
    fn origin(self, work: RECT) -> (i32, i32) {
        let (width, height) = self.size();
        let margin = if self.is_minimal() { 8 } else { MARGIN };
        let direction = self.0.strip_prefix("minimal_").unwrap_or(self.0);
        let x = match direction {
            "top_left" | "bottom_left" => work.left + margin,
            "top_right" | "bottom_right" => work.right - width - margin,
            _ => (work.left + work.right - width) / 2,
        };
        let y = match direction {
            "top_left" | "top_center" | "top_right" => work.top + margin,
            "center" => (work.top + work.bottom - height) / 2,
            _ => work.bottom - height - margin,
        };
        (x, y)
    }
}

impl Default for Position {
    fn default() -> Self {
        Self(DEFAULT_POSITION)
    }
}

pub enum State {
    Recording,
    Transcribing,
    Cancelled,
    Failed,
    ApiSetupRequired,
}

impl State {
    fn title(&self) -> &'static str {
        match self {
            Self::Recording => "녹음 중",
            Self::Transcribing => "변환 중...",
            Self::Cancelled => "녹음 취소됨",
            Self::Failed => "변환 실패",
            Self::ApiSetupRequired => "API 설정 필요",
        }
    }
}

struct Data {
    title: String,
    elapsed: String,
    indicator: Indicator,
    time_warning: bool,
    levels: [f32; 5],
    phase: f32,
    position: Position,
    caption: Caption,
}

#[derive(Clone, Copy, PartialEq)]
enum Indicator {
    None,
    Recording,
    Transcribing,
}

// Some Windows installations lack Korean fonts. Check the selected face
// before drawing, since TextOutW can succeed while displaying missing glyphs.
unsafe fn supports_title(dc: HDC, title: &str) -> bool {
    use windows_sys::Win32::Graphics::Gdi::GetGlyphIndicesW;
    let text: Vec<u16> = title.encode_utf16().collect();
    if text.is_empty() { return true; }
    let mut glyphs = vec![0u16; text.len()];
    let count = GetGlyphIndicesW(dc, text.as_ptr(), text.len() as i32, glyphs.as_mut_ptr(), 1);
    count == text.len() as u32 && !glyphs.iter().any(|&g| g == 0 || g == u16::MAX)
}

#[test]
fn widget_fallback_covers_every_status() {
    for state in [State::Recording, State::Transcribing, State::Cancelled, State::Failed, State::ApiSetupRequired] {
        let fallback = fallback_title(state.title());
        assert!(fallback.is_ascii() && fallback != "Givoice");
    }
    unsafe {
        let dc = CreateCompatibleDC(ptr::null_mut());
        assert!(!dc.is_null());
        let font = CreateFontW(-14, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, wide("Arial").as_ptr());
        assert!(!font.is_null());
        let previous = SelectObject(dc, font as _);
        assert!(supports_title(dc, "Recording"));
        assert!(!supports_title(dc, "녹음 중"));
        SelectObject(dc, previous);
        DeleteObject(font as _);
        DeleteDC(dc);
    }
}

fn fallback_title(title: &str) -> &str {
    match title {
        "녹음 중" => "Recording",
        "변환 중..." => "Transcribing...",
        "녹음 취소됨" => "Cancelled",
        "변환 실패" => "Transcription failed",
        "API 설정 필요" => "API setup required",
        "입력 마이크 없음" => "No microphone",
        "마이크 연결/설정 확인" => "Check microphone",
        _ => "Givoice",
    }
}

fn wide(text: &str) -> Vec<u16> {
    text.encode_utf16().chain(Some(0)).collect()
}

pub unsafe fn register(instance: *mut std::ffi::c_void) -> bool {
    let class = wide("GivoiceNativeOverlay");
    let definition = WNDCLASSW {
        style: 0,
        lpfnWndProc: Some(procedure),
        cbClsExtra: 0,
        cbWndExtra: 0,
        hInstance: instance,
        hIcon: ptr::null_mut(),
        hCursor: LoadCursorW(ptr::null_mut(), IDC_ARROW),
        hbrBackground: ptr::null_mut(),
        lpszMenuName: ptr::null(),
        lpszClassName: class.as_ptr(),
    };
    RegisterClassW(&definition) != 0
}

pub unsafe fn create(instance: *mut std::ffi::c_void, owner: HWND) -> HWND {
    let hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
        wide("GivoiceNativeOverlay").as_ptr(),
        wide("").as_ptr(),
        WS_POPUP,
        0,
        0,
        WIDTH,
        HEIGHT,
        owner,
        ptr::null_mut(),
        instance,
        ptr::null(),
    );
    if !hwnd.is_null() {
        let data = Box::new(Data {
            title: String::new(),
            elapsed: "00:00".into(),
            indicator: Indicator::None,
            time_warning: false,
            levels: [0.0; 5],
            phase: 0.0,
            position: Position::default(),
            caption: Caption::default(),
        });
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, Box::into_raw(data) as isize);
        SetLayeredWindowAttributes(hwnd, 0x00ff00ff, 235, LWA_ALPHA | LWA_COLORKEY);
    }
    hwnd
}

pub unsafe fn set_position(hwnd: HWND, position: &str) {
    if hwnd.is_null() {
        return;
    }
    let data = &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data);
    data.position = Position::parse(position);
    if data.position.is_hidden() {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        position_window(hwnd, data.position);
        InvalidateRect(hwnd, ptr::null(), 1);
    }
}

/// `sure` is how many bytes of `text` are settled; the rest is underlined.
pub unsafe fn set_words(hwnd: HWND, text: &str, sure: usize) {
    if hwnd.is_null() {
        return;
    }
    let data = &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data);
    let text = text.replace(['\r', '\n', '\t'], " ");
    let sure = text.get(..sure).map_or(0, |part| part.encode_utf16().count());
    data.caption.text = text.encode_utf16().collect();
    data.caption.sure = sure;
    InvalidateRect(hwnd, ptr::null(), 0);
}

pub unsafe fn show(hwnd: HWND, state: State) {
    // The words stay while the result is made; any other state replaces them.
    if !hwnd.is_null() && !matches!(state, State::Transcribing) {
        (*(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data)).caption = Caption::default();
    }
    let indicator = match state {
        State::Recording => Indicator::Recording,
        State::Transcribing => Indicator::Transcribing,
        State::Cancelled | State::Failed | State::ApiSetupRequired => Indicator::None,
    };
    show_with_message(hwnd, state.title(), indicator);
}

pub unsafe fn show_message(hwnd: HWND, message: &str) {
    if !hwnd.is_null() {
        (*(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data)).caption = Caption::default();
    }
    show_with_message(hwnd, message, Indicator::None);
}

pub unsafe fn update_recording_time(hwnd: HWND, seconds: u64, warning: bool) {
    if hwnd.is_null() {
        return;
    }
    let data = &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data);
    if data.indicator == Indicator::Recording {
        data.elapsed = format!("{:02}:{:02}", seconds / 60, seconds % 60);
        data.title = format!("녹음 중 ({:02}:{:02})", seconds / 60, seconds % 60);
        data.time_warning = warning;
        InvalidateRect(hwnd, ptr::null(), 0);
    }
}

unsafe fn show_with_message(hwnd: HWND, message: &str, indicator: Indicator) {
    if hwnd.is_null() {
        return;
    }
    let data = &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data);
    data.title = message.into();
    data.indicator = indicator;
    data.time_warning = false;
    data.levels = [0.0; 5];
    data.phase = 0.0;
    if indicator == Indicator::Recording { data.elapsed = "00:00".into(); }
    // "표시 안 함"이면 상태만 기억하고 창은 띄우지 않는다.
    if data.position.is_hidden() {
        ShowWindow(hwnd, SW_HIDE);
        return;
    }
    position_window(hwnd, data.position);
    InvalidateRect(hwnd, ptr::null(), 1);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
}

unsafe fn position_window(hwnd: HWND, position: Position) {
    let mut pointer = mem::zeroed();
    GetCursorPos(&mut pointer);
    let monitor = MonitorFromPoint(pointer, MONITOR_DEFAULTTONEAREST);
    let mut info = MONITORINFO {
        cbSize: mem::size_of::<MONITORINFO>() as u32,
        rcMonitor: mem::zeroed(),
        rcWork: mem::zeroed(),
        dwFlags: 0,
    };
    if GetMonitorInfoW(monitor, &mut info) != 0 {
        let (x, y) = position.origin(info.rcWork);
        let (width, height) = position.size();
        SetWindowPos(hwnd, HWND_TOPMOST, x - position.inset(width), y, position.widest(), height, SWP_NOACTIVATE);
    }
}

pub unsafe fn tick(hwnd: HWND, levels: Option<[f32; 5]>) {
    if hwnd.is_null() {
        return;
    }
    let data = &mut *(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data);
    data.phase += if data.caption.text.is_empty() { 0.4 } else { 0.128 };
    data.levels = levels.unwrap_or([0.0; 5]);
    if !data.caption.text.is_empty() {
        advance_caption(hwnd, data);
    }
    InvalidateRect(hwnd, ptr::null(), 0);
}

unsafe fn text_width(dc: HDC, text: &[u16]) -> i32 {
    let mut size = mem::zeroed();
    GetTextExtentPoint32W(dc, text.as_ptr(), text.len() as i32, &mut size);
    size.cx
}

unsafe fn caption_font() -> windows_sys::Win32::Graphics::Gdi::HFONT {
    CreateFontW(-14, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, wide("Malgun Gothic").as_ptr())
}

unsafe fn advance_caption(hwnd: HWND, data: &mut Data) {
    let dc = GetDC(hwnd);
    let font = caption_font();
    let previous = SelectObject(dc, font as _);
    let caption = &mut data.caption;
    if caption.skip > caption.text.len() {
        caption.skip = 0;
        caption.reach = 0.0;
        caption.reach_goal = 0.0;
    }
    if caption.text.len() - caption.skip > 400 {
        let mut next = caption.text.len() - 200;
        if (0xdc00..=0xdfff).contains(&caption.text[next]) { next -= 1; }
        let removed = text_width(dc, &caption.text[caption.skip..next]) as f32;
        let (lead, tail) = data.position.caption_padding();
        if caption.reach - removed >= (data.position.widest() - lead - tail) as f32 {
            caption.reach -= removed;
            caption.reach_goal -= removed;
            caption.skip = next;
        }
    }
    let length = text_width(dc, &caption.text[caption.skip..]) as f32;
    let speaking = data.indicator == Indicator::Recording && data.levels.iter().any(|v| v * 24.0 >= 1.0);
    // Keep the last visible character in view when a deletion shortens a long line.
    caption.reach = caption.reach.min(length + 12.0);
    caption.reach_goal = caption.reach_goal.min(length + 12.0);
    caption.advance(length + if speaking { 12.0 } else { 0.0 });
    if data.indicator != Indicator::Recording { caption.reach = caption.reach_goal; }
    SelectObject(dc, previous);
    DeleteObject(font as _);
    ReleaseDC(hwnd, dc);
}

/// The words between `lead` and `width - tail`, underlined while unsettled.
unsafe fn draw_caption(dc: HDC, caption: &Caption, lead: i32, width: i32, tail: i32, scroll: i32, height: i32) {
    let font = caption_font();
    let previous = SelectObject(dc, font as _);
    let skip = caption.skip.min(caption.text.len());
    let shown = &caption.text[skip..];
    let mut size = mem::zeroed();
    GetTextExtentPoint32W(dc, shown.as_ptr(), shown.len() as i32, &mut size);
    let (x, y) = (lead - scroll, (height - size.cy) / 2);
    let saved = SaveDC(dc);
    IntersectClipRect(dc, lead, 0, width - tail, height);
    SetTextColor(dc, 0x00ffffff);
    TextOutW(dc, x, y, shown.as_ptr(), shown.len() as i32);
    let sure = caption.sure.saturating_sub(skip).min(shown.len());
    if sure < shown.len() {
        let line = RECT { left: x + text_width(dc, &shown[..sure]), top: y + size.cy - 1, right: x + size.cx, bottom: y + size.cy };
        let brush = CreateSolidBrush(0x00ffffff);
        FillRect(dc, &line, brush);
        DeleteObject(brush as _);
    }
    RestoreDC(dc, saved);
    SelectObject(dc, previous);
    DeleteObject(font as _);
}

pub unsafe fn hide(hwnd: HWND) {
    if !hwnd.is_null() {
        (*(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data)).caption = Caption::default();
        ShowWindow(hwnd, SW_HIDE);
    }
}

pub unsafe fn destroy(hwnd: HWND) {
    if !hwnd.is_null() {
        DestroyWindow(hwnd);
    }
}

unsafe fn draw_spinner(dc: HDC, phase: f32, x: i32, y: i32, size: i32) {
    let frames = ["\u{280b}", "\u{2819}", "\u{2839}", "\u{2838}", "\u{283c}", "\u{2834}", "\u{2826}", "\u{2827}"];
    let frame = frames[(phase as usize) % frames.len()];
    let glyph: Vec<u16> = frame.encode_utf16().collect();
    SetTextColor(dc, 0x00b0b0b0);
    let spinner_font = CreateFontW(
        -size, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0,
        wide("Segoe UI Symbol").as_ptr(),
    );
    if !spinner_font.is_null() {
        let previous_font = SelectObject(dc, spinner_font as _);
        let mut glyph_size = mem::zeroed();
        GetTextExtentPoint32W(
            dc,
            glyph.as_ptr(),
            glyph.len() as i32,
            &mut glyph_size,
        );
        TextOutW(
            dc,
            x - glyph_size.cx / 2,
            y - glyph_size.cy / 2,
            glyph.as_ptr(),
            glyph.len() as i32,
        );
        SelectObject(dc, previous_font);
        DeleteObject(spinner_font as _);
    } else {
        TextOutW(dc, x - 7, y - 7, glyph.as_ptr(), glyph.len() as i32);
    }
}

unsafe fn paint_widget(hwnd: HWND, dc: HDC) {
            let pointer = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const Data;
            let position = if pointer.is_null() { Position::default() } else { (*pointer).position };
            let (base, height) = position.size();
            let (lead, tail) = position.caption_padding();
            let caption = (!pointer.is_null()).then(|| &(*pointer).caption).filter(|c| !c.text.is_empty());
            let (width, scroll) = caption.map_or((base, 0), |c| c.layout(base, position.widest(), lead, tail));
            SetViewportOrgEx(dc, position.inset(width), 0, ptr::null_mut());
            let background = CreateSolidBrush(0x001a1a1a);
            let old_brush = SelectObject(dc, background as _);
            let old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
            RoundRect(dc, 0, 0, width, height, height, height);
            SelectObject(dc, old_brush);
            DeleteObject(background as _);
            SetBkMode(dc, 1);
            SetTextColor(dc, 0x00ffffff);
            let old_font = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
            if GetWindowLongPtrW(hwnd, GWLP_USERDATA) != 0 {
                let data = &*(GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const Data);
                if position.is_minimal() {
                    if data.indicator != Indicator::Recording {
                        let alpha = 0.3 + 0.6 * (0.5 + 0.5 * (data.phase * std::f32::consts::PI / 4.0).cos());
                        // GDI has no per-primitive alpha: blend white over the pill's 0x1a background.
                        let gray = (26.0 + (255.0 - 26.0) * alpha).round() as u32;
                        let brush = CreateSolidBrush(gray | (gray << 8) | (gray << 16));
                        SelectObject(dc, brush as _);
                        Ellipse(dc, 10, 11, 18, 19);
                        SelectObject(dc, old_brush);
                        DeleteObject(brush as _);
                    }
                    if data.indicator == Indicator::Recording {
                        let level = data.levels.iter().copied().fold(0.0_f32, f32::max).clamp(0.0, 1.0);
                        let diameter = (6.0 + level * 6.0).round() as i32;
                        let left = 14 - diameter / 2;
                        let top = 15 - diameter / 2;
                        let brush = CreateSolidBrush(0x004747ff);
                        SelectObject(dc, brush as _);
                        Ellipse(dc, left, top, left + diameter, top + diameter);
                        SelectObject(dc, old_brush);
                        DeleteObject(brush as _);
                    }
                    if let Some(caption) = caption {
                        draw_caption(dc, caption, lead, width, tail, scroll, height);
                    }
                    let font = CreateFontW(-14, 0, 0, 0, 500, 0, 0, 0, 1, 0, 0, 0, 0, wide("Consolas").as_ptr());
                    if !font.is_null() { SelectObject(dc, font as _); }
                    SetTextColor(dc, if data.time_warning { 0x005959ff } else { 0x00ffffff });
                    let time: Vec<u16> = data.elapsed.encode_utf16().collect();
                    TextOutW(dc, 25, 7, time.as_ptr(), time.len() as i32);
                    SelectObject(dc, old_font);
                    if !font.is_null() { DeleteObject(font as _); }
                    SelectObject(dc, old_pen);
                    return;
                }
                let font = CreateFontW(-14, 0, 0, 0, 400, 0, 0, 0, 1, 0, 0, 0, 0, wide("Malgun Gothic").as_ptr());
                if !font.is_null() { SelectObject(dc, font as _); }
                let korean = supports_title(dc, &data.title);
                if !korean {
                    static REPORTED: std::sync::Once = std::sync::Once::new();
                    REPORTED.call_once(|| crate::debug_log::log(|| "overlay fallback=english reason=missing_glyphs".into()));
                }
                let title = if korean { data.title.as_str() } else { fallback_title(&data.title) };
                if let Some(caption) = caption {
                    draw_caption(dc, caption, lead, width, tail, scroll, height);
                } else if data.indicator == Indicator::Recording {
                    if let Some(time) = data.title.strip_prefix("녹음 중 ") {
                        let prefix: Vec<u16> = (if korean { "녹음 중 " } else { "Recording " }).encode_utf16().collect();
                        let time: Vec<u16> = time.encode_utf16().collect();
                        TextOutW(dc, 40, 18, prefix.as_ptr(), prefix.len() as i32);
                        let mut prefix_size = mem::zeroed();
                        GetTextExtentPoint32W(
                            dc,
                            prefix.as_ptr(),
                            prefix.len() as i32,
                            &mut prefix_size,
                        );
                        SetTextColor(
                            dc,
                            if data.time_warning {
                                0x005959ff
                            } else {
                                0x008d8d8d
                            },
                        );
                        TextOutW(
                            dc,
                            40 + prefix_size.cx,
                            18,
                            time.as_ptr(),
                            time.len() as i32,
                        );
                    } else {
                        let title: Vec<u16> = title.encode_utf16().collect();
                        TextOutW(dc, 40, 18, title.as_ptr(), title.len() as i32);
                    }
                } else if data.indicator == Indicator::Transcribing {
                    let title: Vec<u16> = title.encode_utf16().collect();
                    TextOutW(dc, 40, 18, title.as_ptr(), title.len() as i32);
                } else {
                    let title: Vec<u16> = title.encode_utf16().collect();
                    TextOutW(dc, 20, 18, title.as_ptr(), title.len() as i32);
                }
                SelectObject(dc, old_font);
                if !font.is_null() { DeleteObject(font as _); }
                if data.indicator == Indicator::Recording {
                    let brush = CreateSolidBrush(0x004747ff);
                    SelectObject(dc, brush as _);
                    Ellipse(dc, 19, 19, 31, 31);
                    SelectObject(dc, old_brush);
                    DeleteObject(brush as _);
                } else if data.indicator == Indicator::Transcribing {
                    draw_spinner(dc, data.phase, 25, 24, 15);
                }
                for index in 0..5 {
                    let height = (4.0 + data.levels[index as usize] * 24.0) as i32;
                    let x = width - 50 + index * 7;
                    RoundRect(
                        dc,
                        x,
                        (HEIGHT - height) / 2,
                        x + 3,
                        (HEIGHT + height) / 2,
                        3,
                        3,
                    );
                }
            }
            SelectObject(dc, old_pen);
            SelectObject(dc, old_font);
}

unsafe extern "system" fn procedure(
    hwnd: HWND,
    message: u32,
    wparam: usize,
    lparam: isize,
) -> isize {
    match message {
        WM_PAINT => {
            let mut paint: PAINTSTRUCT = mem::zeroed();
            let screen = BeginPaint(hwnd, &mut paint);
            let pointer = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const Data;
            let position = if pointer.is_null() { Position::default() } else { (*pointer).position };
            let (full, tall) = (position.widest(), position.size().1);
            let dc = CreateCompatibleDC(screen);
            let bitmap = CreateCompatibleBitmap(screen, full, tall);
            let old_bitmap = SelectObject(dc, bitmap as _);
            let transparent = CreateSolidBrush(0x00ff00ff);
            FillRect(dc, &RECT { left: 0, top: 0, right: full, bottom: tall }, transparent);
            DeleteObject(transparent as _);
            paint_widget(hwnd, dc);
            SetViewportOrgEx(dc, 0, 0, ptr::null_mut());
            BitBlt(screen, 0, 0, full, tall, dc, 0, 0, SRCCOPY);
            SelectObject(dc, old_bitmap);
            DeleteObject(bitmap as _);
            DeleteDC(dc);
            EndPaint(hwnd, &paint);
            0
        }
        WM_DESTROY => {
            let pointer = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *mut Data;
            if !pointer.is_null() {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                drop(Box::from_raw(pointer));
            }
            0
        }
        _ => DefWindowProcW(hwnd, message, wparam, lparam),
    }
}

#[cfg(test)]
mod tests {
    use super::{Position, HEIGHT, MARGIN, WIDTH};
    use windows_sys::Win32::Foundation::RECT;

    const WORK: RECT = RECT {
        left: 0,
        top: 0,
        right: 1920,
        bottom: 1080,
    };

    #[test]
    fn widens_with_the_words_then_slides_them() {
        let mut caption = super::Caption::default();
        for _ in 0..80 {
            caption.advance(50.0);
        }
        let normal = Position::parse("bottom_center");
        assert_eq!(normal.size(), (260, 52));
        let (lead, tail) = normal.caption_padding();
        assert_eq!(caption.layout(260, normal.widest(), lead, tail), (260, 0));
        for _ in 0..80 {
            caption.advance(500.0);
        }
        assert_eq!(caption.layout(260, normal.widest(), lead, tail), (570, 500 - 468));
        let mini = Position::parse("minimal_bottom_center");
        assert_eq!(mini.size(), (69, 30));
        assert_eq!(mini.inset(69), 198);
        assert_eq!(caption.layout(69, mini.widest(), 74, 12), (465, 121));
        caption.advance(420.0);
        assert_eq!(caption.layout(69, mini.widest(), 74, 12), (465, 121));
        assert!(Position::parse("hidden").is_hidden());
        assert_eq!(Position::parse("bottom_left").inset(260), 0);
        assert_eq!(Position::parse("bottom_center").inset(260), 155);
        assert_eq!(Position::parse("bottom_right").inset(570), 0);
    }

    #[test]
    fn places_widget_at_the_requested_corner() {
        assert_eq!(Position::parse("minimal_top_left").origin(WORK), (8, 8));
        assert_eq!(Position::parse("minimal_bottom_right").origin(WORK), (1920 - 69 - 8, 1080 - 30 - 8));
        assert_eq!(Position::parse("minimal_center").origin(WORK), ((1920 - 69) / 2, (1080 - 30) / 2));
        assert_eq!(super::POSITIONS.len(), 15);
        assert_eq!(Position::parse("top_left").origin(WORK), (MARGIN, MARGIN));
        assert_eq!(
            Position::parse("top_right").origin(WORK),
            (1920 - WIDTH - MARGIN, MARGIN)
        );
        assert_eq!(
            Position::parse("bottom_left").origin(WORK),
            (MARGIN, 1080 - HEIGHT - MARGIN)
        );
        assert_eq!(
            Position::parse("bottom_right").origin(WORK),
            (1920 - WIDTH - MARGIN, 1080 - HEIGHT - MARGIN)
        );
        assert_eq!(
            Position::parse("center").origin(WORK),
            ((1920 - WIDTH) / 2, (1080 - HEIGHT) / 2)
        );
        assert_eq!(
            Position::parse("top_center").origin(WORK),
            ((1920 - WIDTH) / 2, MARGIN)
        );
    }

    /// 보조 모니터처럼 원점이 0이 아닌 작업 영역에서도 그 화면 안에 놓인다.
    fn offset_work() -> RECT {
        RECT {
            left: 1920,
            top: -200,
            right: 3840,
            bottom: 880,
        }
    }

    #[test]
    fn honours_work_area_offset() {
        assert_eq!(
            Position::parse("top_left").origin(offset_work()),
            (1920 + MARGIN, -200 + MARGIN)
        );
        assert_eq!(
            Position::parse("bottom_center").origin(offset_work()),
            ((1920 + 3840 - WIDTH) / 2, 880 - HEIGHT - MARGIN)
        );
    }

    #[test]
    fn hidden_is_the_first_choice_and_reports_itself() {
        assert_eq!(super::POSITIONS[0].0, super::HIDDEN_POSITION);
        assert!(Position::parse(super::HIDDEN_POSITION).is_hidden());
        assert!(!Position::parse("bottom_center").is_hidden());
        assert!(!Position::default().is_hidden());
    }

    #[test]
    fn unknown_position_falls_back_to_the_default() {
        assert_eq!(
            Position::parse("nowhere").origin(WORK),
            Position::default().origin(WORK)
        );
    }
}
