use super::*;

fn tone(level: i16) -> Vec<u8> {
    (0..PACKET / 2)
        .flat_map(|i| if i % 2 == 0 { level } else { -level }.to_le_bytes())
        .collect()
}

fn feed(voice: &mut Voice, level: i16, packets: u32) {
    for _ in 0..packets {
        voice.feed(&tone(level));
    }
}

#[test]
fn speech_is_told_apart_from_a_noisy_room() {
    // Levels measured on a real microphone: room 700, speech 3500.
    let mut voice = Voice::default();
    feed(&mut voice, 700, 30);
    assert!(!voice.listening(), "room noise is not speech");
    feed(&mut voice, 3500, 1);
    feed(&mut voice, 700, 5);
    assert!(!voice.listening(), "a click is not speech");
    feed(&mut voice, 3500, 5);
    assert!(voice.listening() && !voice.paused());
    feed(&mut voice, 800, PAUSE_PACKETS);
    assert!(voice.paused());
    voice.committed();
    feed(&mut voice, 700, 60);
    assert!(!voice.fresh, "text arriving now was made up");
}

#[test]
fn speech_resumed_before_the_commit_reply_is_kept() {
    let mut voice = Voice::default();
    feed(&mut voice, 100, 5);
    feed(&mut voice, 3000, 5);
    voice.committed();
    assert!(voice.listening());
}

#[test]
fn dots_show_speech_that_has_no_text_yet() {
    let live = Live(Input::default());
    for level in [700, 3500, 3500] {
        live.input().push(&tone(level));
    }
    assert_eq!(live.partial().as_deref(), Some("..."));
    assert_eq!(live.partial(), None);
    {
        let mut b = live.0.buffers.lock().unwrap();
        b.text = "안녕".into();
        b.pending = true;
    }
    assert_eq!(live.partial().as_deref(), Some("안녕"));
}

#[test]
fn only_an_isolated_timed_filler_in_trailing_silence_is_omitted() {
    let event = json!({"text":"응.", "words":[{"text":"응","type":"word","start":10.48,"end":10.50}]});
    assert!(silent_filler("응.", &event, 9.02, 10.52));
    assert!(!silent_filler("응.", &event, 0.0, 10.52));
    assert!(!silent_filler("응.", &event, 10.51, 10.52));
    assert!(!silent_filler("나의 대답은? 응.", &event, 9.02, 10.52));
    assert!(!silent_filler("응.", &json!({"text":"응."}), 9.02, 10.52));
    let spoken = json!({"text":"응.", "words":[{"text":"응","type":"word","start":9.1,"end":9.4}]});
    assert!(!silent_filler("응.", &spoken, 9.02, 10.52));
    let empty = json!({"text":"네.", "words":[]});
    assert!(silent_filler("네.", &empty, 6.604, 7.8));
    assert!(!silent_filler("네.", &empty, 0.0, 7.8));
    assert!(!silent_filler("응.", &empty, 6.604, 7.8));
    let short = json!({"text":"음.", "words":[{"text":"음.","type":"word","start":8.96,"end":9.04}]});
    assert!(silent_filler("음.", &short, 7.74, 9.06));
    for (end, expected) in [(8.15, true), (8.151, false), (8.18, false)] {
        let event = json!({"text":"응.", "words":[{"text":"응","type":"word","start":8.0,"end":end}]});
        assert_eq!(silent_filler("응.", &event, 7.74, 9.06), expected);
    }
    let english = json!({"text":"Uh.", "words":[{"text":"Uh","type":"word","start":8.0,"end":8.12}]});
    assert!(!silent_filler("Uh.", &english, 7.74, 9.06));
}

#[test]
fn late_completions_keep_turn_order() {
    let mut t = Transcript::default();
    t.item("a").delta.push_str("첫 번째");
    t.item("b").delta.push_str("두 번");
    t.item("b").done = Some("두 번째".into());
    assert!(!t.settle());
    assert_eq!(t.display(), "첫 번째 두 번째");
    assert_eq!(t.stable, "");
    t.item("a").done = Some("첫 번째.".into());
    assert!(t.settle());
    assert_eq!(t.stable, "첫 번째. 두 번째");
}

#[test]
fn committed_words_do_not_come_back_as_interim_text() {
    let mut t = Transcript {
        echo: letters("오늘은 청사별시법합니다."),
        ..Transcript::default()
    };
    // Recorded from the service right after that commit.
    for ghost in ["청사별시법.", "합니다", ".", ""] {
        t.hear(ghost);
        assert_eq!(t.interim, "", "{ghost}");
    }
    t.hear("두");
    assert_eq!(t.interim, "두");
    t.hear("합니다");
    assert_eq!(t.interim, "합니다", "only the first words after a commit");
}

#[test]
fn interim_text_ignores_lone_fillers_and_cut_off_guesses() {
    let mut t = Transcript::default();
    for noise in ["아.", "응.", "음.", "네."] {
        t.hear(noise);
        assert_eq!(t.interim, "");
    }
    t.hear("어, 오케이");
    assert_eq!(t.interim, "어, 오케이");
    t.hear("오른쪽 끝에 살짝 비어도 전사할 공간이");
    t.hear("오른쪽 끝에");
    assert_eq!(t.interim, "오른쪽 끝에 살짝 비어도 전사할 공간이");
    t.hear("오른쪽 끝에 살짝 비어도 전사할");
    assert_eq!(t.interim, "오른쪽 끝에 살짝 비어도 전사할", "small revisions apply");
}

#[test]
fn request_carries_language_and_recognition_words() {
    let config = Config {
        model: SCRIBE[0].into(),
        key: String::new(),
        language: "ko".into(),
        keyterms: "지보이스\n\nA&B".into(),
        no_verbatim: false,
    };
    let url = scribe_url(&config);
    assert!(url.contains("commit_strategy=vad&vad_silence_threshold_secs=1.0"));
    assert!(url.contains("&language_code=ko&keyterms=%EC%A7%80"));
    assert!(url.ends_with("&keyterms=A%26B"));
    let transcription = &setup(&config)["session"]["audio"]["input"]["transcription"];
    assert_eq!(transcription["languages"], json!(["ko"]));
    assert_eq!(transcription["keywords"], json!(["지보이스", "A&B"]));
}

/// Streams a 16 kHz mono WAV to the real service at speaking speed:
/// GV_LIVE_KEY=… GV_LIVE_WAV=… cargo test live_service -- --ignored --nocapture
#[test]
#[ignore]
fn live_service() {
    let var = |name| std::env::var(name).unwrap_or_default();
    let key = var("GV_LIVE_KEY");
    let model = if key.starts_with("sk-") {
        OPENAI.to_owned()
    } else {
        std::env::var("GV_LIVE_MODEL").unwrap_or(SCRIBE[0].to_owned())
    };
    let wav = std::fs::read(var("GV_LIVE_WAV")).expect("GV_LIVE_WAV");
    let live = Live::start(Config {
        model,
        key,
        language: var("GV_LIVE_LANGUAGE"),
        keyterms: var("GV_LIVE_TERMS"),
        no_verbatim: false,
    });
    let start = Instant::now();
    let show = |live: &Live| {
        if let Some(text) = live.partial() {
            println!("{:6.2} partial   {text}", start.elapsed().as_secs_f64());
        }
        if let Some(text) = live.confirmed() {
            println!("{:6.2} CONFIRMED {text}", start.elapsed().as_secs_f64());
        }
    };
    for chunk in wav[44..].chunks(PACKET) {
        live.input().push(chunk);
        std::thread::sleep(Duration::from_millis(100));
        show(&live);
    }
    println!("{:6.2} audio end", start.elapsed().as_secs_f64());
    let result = live.finish(|| false);
    show(&live);
    println!("{:6.2} result {result:?}", start.elapsed().as_secs_f64());
    assert!(result.is_ok());
}
