//! What one recording has typed into the target window. Only these characters
//! are ever erased; the editor's contents are never read. Once the user types or
//! clicks (a send button, for instance), what was typed is left alone and only the
//! words after it are typed. Nothing is typed while another window is in front.

use std::sync::atomic::{AtomicBool, Ordering};
use windows_sys::Win32::{
    Foundation::HWND,
    UI::{
        Input::KeyboardAndMouse::{
            GetAsyncKeyState, SendInput, INPUT, INPUT_0, INPUT_KEYBOARD, KEYBDINPUT,
            KEYEVENTF_KEYUP, KEYEVENTF_UNICODE, VK_BACK, VK_CONTROL, VK_LBUTTON, VK_LWIN, VK_MENU,
            VK_RBUTTON, VK_RWIN,
        },
        WindowsAndMessaging::GetForegroundWindow,
    },
};

/// Set by the keyboard hook when the user presses a key of their own.
pub static USER_TYPED: AtomicBool = AtomicBool::new(false);

pub struct Typing {
    written: String,
    touched: bool,
    target: HWND,
    marker: usize,
    /// Words the user has already taken over; never typed again.
    sent_words: usize,
}

/// Characters to erase from the end and text to append to turn `written` into `text`.
fn change<'a>(written: &str, text: &'a str) -> (usize, &'a str) {
    let same: usize = written
        .chars()
        .zip(text.chars())
        .take_while(|(a, b)| a == b)
        .map(|(a, _)| a.len_utf8())
        .sum();
    (written[same..].chars().count(), &text[same..])
}

fn down(key: u16) -> bool {
    unsafe { GetAsyncKeyState(i32::from(key)) < 0 }
}

impl Typing {
    pub fn new(marker: usize) -> Self {
        Self {
            written: String::new(),
            touched: false,
            target: unsafe { GetForegroundWindow() },
            marker,
            sent_words: 0,
        }
    }

    pub fn prefers_bubble() -> bool {
        let mut name = [0u16; 128];
        let n = unsafe {
            windows_sys::Win32::UI::WindowsAndMessaging::GetClassNameW(
                GetForegroundWindow(), name.as_mut_ptr(), name.len() as i32)
        };
        matches!(String::from_utf16_lossy(&name[..n as usize]).as_str(),
            "ConsoleWindowClass" | "CASCADIA_HOSTING_WINDOW_CLASS" | "VirtualConsoleClass")
    }

    pub fn rejected(&self) -> bool { self.touched }

    pub fn is_empty(&self) -> bool {
        self.written.is_empty() && self.sent_words == 0
    }

    /// Leaves what is in the field and continues after it.
    fn sent(&mut self) {
        self.sent_words += self.written.split_whitespace().count();
        self.written.clear();
    }

    /// What of the whole utterance still belongs in the field.
    pub fn remaining(&self, text: &str) -> String {
        let rest = if self.sent_words == 0 {
            text.to_owned()
        } else {
            text.split_whitespace().skip(self.sent_words).collect::<Vec<_>>().join(" ")
        };
        rest
    }

    /// False once the typed text can no longer be safely changed.
    pub fn usable(&mut self) -> bool {
        if !self.written.is_empty() {
            let clicked = unsafe {
                GetAsyncKeyState(i32::from(VK_LBUTTON)) != 0 || GetAsyncKeyState(i32::from(VK_RBUTTON)) != 0
            };
            if USER_TYPED.swap(false, Ordering::Relaxed) || clicked {
                self.sent();
            }
        }
        !self.touched && self.target == unsafe { GetForegroundWindow() }
    }

    fn send(&mut self, keys: &[(u16, u16, u32)]) -> bool {
        if keys.is_empty() {
            return true;
        }
        let inputs: Vec<INPUT> = keys
            .iter()
            .flat_map(|&(key, scan, flags)| [(key, scan, flags), (key, scan, flags | KEYEVENTF_KEYUP)])
            .map(|(key, scan, flags)| INPUT {
                r#type: INPUT_KEYBOARD,
                Anonymous: INPUT_0 {
                    ki: KEYBDINPUT { wVk: key, wScan: scan, dwFlags: flags, time: 0, dwExtraInfo: self.marker },
                },
            })
            .collect();
        let sent = unsafe {
            SendInput(inputs.len() as u32, inputs.as_ptr(), std::mem::size_of::<INPUT>() as i32)
        };
        // A window running as administrator rejects the input.
        self.touched |= sent != inputs.len() as u32;
        !self.touched
    }

    /// Erases the changed end and returns the text still to be inserted.
    pub fn rewind<'a>(&mut self, text: &'a str) -> &'a str {
        let (erase, append) = change(&self.written, text);
        if self.send(&vec![(VK_BACK, 0, 0); erase]) {
            for _ in 0..erase {
                self.written.pop();
            }
        }
        append
    }

    pub fn update(&mut self, text: &str) {
        // A held modifier would turn Backspace into a shortcut.
        if [VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN].iter().any(|&key| down(key)) || !self.usable() {
            return;
        }
        if self.written.is_empty() {
            USER_TYPED.store(false, Ordering::Relaxed);
            unsafe {
                GetAsyncKeyState(i32::from(VK_LBUTTON));
                GetAsyncKeyState(i32::from(VK_RBUTTON));
            }
        }
        let text = self.remaining(text);
        let append = self.rewind(&text);
        let keys: Vec<(u16, u16, u32)> =
            append.encode_utf16().map(|unit| (0, unit, KEYEVENTF_UNICODE)).collect();
        if self.send(&keys) {
            self.written.push_str(append);
        }
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn typing_changes_only_the_differing_end() {
        assert_eq!(super::change("오늘 날씨가 조", "오늘 날씨가 좋아요"), (1, "좋아요"));
        assert_eq!(super::change("abc", ""), (3, ""));
        assert_eq!(super::change("", "가"), (0, "가"));
        let mut typing = super::Typing::new(0);
        typing.written = "먼저 보낼게요".into();
        typing.sent();
        assert_eq!(typing.remaining("먼저 보낼게요. 다음 말"), "다음 말");
    }
}
