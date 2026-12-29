#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod audio;
mod spectrum;
mod chime;
mod debug_log;
mod keys;
mod live_editor;
mod login_item;
mod mute;
mod overlay;
mod resource_cache;
mod settings;
mod system_speech;
mod transcriber;
mod ui;

fn main() {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    if let [arg] = arguments.as_slice() {
        if let Some(expected) = arg.strip_prefix("--update-probe=") {
            std::process::exit(i32::from(Some(expected) != option_env!("GIVOICE_VERSION")));
        }
    }
    if arguments.is_empty() && givoice_updater::launch_update() {
        return;
    }
    if arguments.as_slice() == ["--config-path"] {
        println!("{}", settings::directory().join("config.toml").display());
        return;
    }
    if arguments.as_slice() == ["--help"] || arguments.as_slice() == ["-h"] {
        println!("Givoice voice input\n  --config-path  Print preferences path; no GUI is started\nOffline settings guide: readme.txt beside Givoice.exe\nQuit before editing preferences; relaunch afterward.");
        return;
    }
    if let Err(error) = ui::run() {
        debug_log::log(|| format!("app startup/runtime failed: {error}"));
        eprintln!("Givoice: {error}");
        unsafe {
            use windows_sys::Win32::UI::WindowsAndMessaging::{MessageBoxW, MB_ICONERROR, MB_OK};
            let title: Vec<u16> = "Givoice\0".encode_utf16().collect();
            let message: Vec<u16> = format!("{error}\0").encode_utf16().collect();
            MessageBoxW(
                std::ptr::null_mut(),
                message.as_ptr(),
                title.as_ptr(),
                MB_OK | MB_ICONERROR,
            );
        }
    }
}
