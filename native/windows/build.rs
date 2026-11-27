use image::{imageops, ImageFormat, ImageReader};
use std::{env, path::PathBuf};

fn main() {
    let shared = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../shared/audio");
    println!("cargo:rerun-if-changed={}", shared.display());
    let mut audio = cc::Build::new();
    audio.include(shared.join("include"))
        .include(shared.join("vendor/libfvad/include"))
        .file(shared.join("audio_trim.c"))
        .file(shared.join("audio_upload.c"))
        .define("HAVE_CONFIG_H", None);
    for directory in ["", "include", "celt", "silk", "silk/float"] {
        audio.include(shared.join("vendor/opus").join(directory));
    }
    for source in std::fs::read_to_string(shared.join("vendor/opus/sources.txt"))
        .expect("read portable Opus source list").lines() {
        audio.file(shared.join("vendor/opus").join(source));
    }
    for directory in ["vendor/libfvad/src", "vendor/libfvad/src/vad", "vendor/libfvad/src/signal_processing"] {
        for entry in std::fs::read_dir(shared.join(directory)).expect("read shared VAD sources") {
            let source = entry.expect("VAD source entry").path();
            if source.extension().is_some_and(|extension| extension == "c") { audio.file(source); }
        }
    }
    audio.std("c11").compile("givoice_audio");
    println!("cargo:rerun-if-changed=givoice.rc");
    println!("cargo:rerun-if-changed=../../assets/givoice.ico");
    embed_resource::compile("givoice.rc", embed_resource::NONE)
        .manifest_required()
        .expect("embed Givoice executable icon");

    let source = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../assets/givoice-menu.png");
    println!("cargo:rerun-if-changed={}", source.display());
    let source_icon = ImageReader::open(&source)
        .expect("open Givoice icon")
        .decode()
        .expect("decode Givoice icon")
        .to_rgba8();
    // The macOS menu asset has padding; fill the smaller Windows notification slot.
    let icon = imageops::resize(
        &imageops::crop_imm(&source_icon, 5, 5, 54, 54).to_image(),
        64,
        64,
        imageops::FilterType::Lanczos3,
    );
    // 트레이 아이콘은 상태마다 색만 다르다. 평소에는 하늘색, 녹음 중에는 빨강,
    // 변환 중에는 주황 — 위젯을 꺼 둔 사용자가 색만 보고 상태를 알 수 있게 한다.
    let out_dir = PathBuf::from(env::var_os("OUT_DIR").expect("OUT_DIR"));
    for (name, [red, green, blue]) in [
        ("givoice-tray.png", [14u8, 165, 233]),
        ("givoice-tray-recording.png", [232u8, 52, 52]),
        ("givoice-tray-transcribing.png", [240u8, 158, 32]),
    ] {
        let mut tinted = icon.clone();
        for pixel in tinted.pixels_mut() {
            pixel.0[0] = red;
            pixel.0[1] = green;
            pixel.0[2] = blue;
        }
        tinted
            .save_with_format(out_dir.join(name), ImageFormat::Png)
            .expect("write Windows tray icon");
    }
}
