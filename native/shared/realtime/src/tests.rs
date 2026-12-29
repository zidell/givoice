use super::*;
use std::{net::TcpListener, thread};
use tungstenite::{protocol::Role, WebSocket};

#[test]
fn terminal_resumes_after_an_earlier_correction_without_guessing() {
    assert_eq!(
        continuation("어제 사과를", "오늘 사과를, 받았다"),
        Some(" 받았다")
    );
    assert_eq!(continuation("어제 사과를", "오늘 사과를 사과를"), None);
    assert_eq!(continuation("어제 사과를", "오늘 사과는"), None);
    assert_eq!(continuation("어제 사과를", "오늘 사과를 [enter]"), None);
}

#[test]
fn multiple_checkpoints_do_not_finish_a_long_turn() {
    let mut segments = Segments::default();
    let loud = [127; 3200];
    for i in 1..=650 {
        let quiet = i == 202;
        assert_eq!(
            segments.checkpoint(if quiet { &[0; 3200] } else { &loud }),
            i == 202 || i == 442
        );
    }
    assert!(!segments.final_reply(false));
    assert!(!segments.final_reply(true));
    assert!(segments.final_reply(true));
}

#[test]
fn long_scribe_turn_survives_late_commits_and_keeps_the_tail() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let tcp = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
    tcp.set_read_timeout(Some(Duration::from_millis(10)))
        .unwrap();
    let server = listener.accept().unwrap().0;
    server
        .set_read_timeout(Some(Duration::from_secs(5)))
        .unwrap();
    let mut peer = WebSocket::from_raw_socket(server, Role::Server, None);
    let live = Live(Input::default());
    let worker = live.input();
    let task = thread::spawn(move || {
        let mut client = WebSocket::from_raw_socket(tcp, Role::Client, None);
        let result = pump(&worker, false, &mut client);
        worker.buffers.lock().unwrap().result = Some(result);
    });
    let send = |ws: &mut WebSocket<TcpStream>, kind: &str, text: &str| {
        ws.send(Message::text(
            json!({"message_type":kind,"text":text}).to_string(),
        ))
        .unwrap();
    };
    let read = |ws: &mut WebSocket<TcpStream>| -> Value {
        serde_json::from_str(ws.read().unwrap().to_text().unwrap()).unwrap()
    };
    send(&mut peer, "session_started", "");
    live.input().push(&[127; 3200]);
    for batch in 0..6 {
        live.input().push(&vec![127; 100 * 3200]);
        for i in 1..=100 {
            let frame = read(&mut peer);
            let index = batch * 100 + i;
            assert_eq!(frame["commit"], index == 240 || index == 480);
            if index == 240 {
                send(&mut peer, "committed_transcript", "첫 구간");
            }
            if index == 265 {
                send(&mut peer, "partial_transcript", "계속");
            }
        }
        if batch == 2 {
            let deadline = Instant::now() + Duration::from_secs(3);
            while live.partial().as_deref() != Some("첫 구간 계속") {
                assert!(Instant::now() < deadline);
                thread::sleep(Duration::from_millis(10));
            }
        }
    }
    let finish = thread::spawn(move || live.finish(|| false));
    assert_eq!(read(&mut peer)["commit"], true);
    send(&mut peer, "committed_transcript", "둘째 구간");
    send(&mut peer, "committed_transcript", "마지막 말");
    assert_eq!(
        finish.join().unwrap().unwrap(),
        "첫 구간 둘째 구간 마지막 말"
    );
    task.join().unwrap();
}

#[test]
fn streaming_both_protocols() {
    for openai in [true, false] {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let tcp = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        tcp.set_read_timeout(Some(Duration::from_millis(20)))
            .unwrap();
        let server = listener.accept().unwrap().0;
        server
            .set_read_timeout(Some(Duration::from_secs(3)))
            .unwrap();
        let mut peer = WebSocket::from_raw_socket(server, Role::Server, None);
        let live = Live(Input::default());
        let worker = live.input();
        let task = thread::spawn(move || {
            let mut client = WebSocket::from_raw_socket(tcp, Role::Client, None);
            let result = pump(&worker, openai, &mut client);
            worker.buffers.lock().unwrap().result = Some(result);
        });
        live.input().push(&[0; 6400]);
        let ready = if openai {
            json!({"type":"session.updated"})
        } else {
            json!({"message_type":"session_started"})
        };
        peer.send(Message::text(ready.to_string())).unwrap();
        let audio: Value = serde_json::from_str(peer.read().unwrap().to_text().unwrap()).unwrap();
        let b64 = audio[if openai { "audio" } else { "audio_base_64" }]
            .as_str()
            .unwrap();
        assert_eq!(
            STANDARD.decode(b64).unwrap().len(),
            if openai { 4800 } else { 3200 }
        );
        if openai {
            for part in ["안", "녕"] {
                peer.send(Message::text(json!({"type":"conversation.item.input_audio_transcription.delta","delta":part}).to_string())).unwrap();
            }
        } else {
            for part in ["안", "안녕"] {
                peer.send(Message::text(
                    json!({"message_type":"partial_transcript","text":part}).to_string(),
                ))
                .unwrap();
            }
        }
        let deadline = Instant::now() + Duration::from_secs(3);
        while live.partial().as_deref() != Some("안녕") {
            assert!(Instant::now() < deadline);
            thread::sleep(Duration::from_millis(10));
        }
        let finish = thread::spawn(move || live.finish(|| false));
        let last: Value = serde_json::from_str(peer.read().unwrap().to_text().unwrap()).unwrap();
        let response = if openai {
            assert_eq!(last["type"], "input_audio_buffer.append");
            let event: Value =
                serde_json::from_str(peer.read().unwrap().to_text().unwrap()).unwrap();
            assert_eq!(event["type"], "input_audio_buffer.commit");
            json!({"type":"conversation.item.input_audio_transcription.completed","transcript":"안녕!"})
        } else {
            assert_eq!(last["commit"], true);
            json!({"message_type":"committed_transcript","text":"안녕!"})
        };
        peer.send(Message::text(response.to_string())).unwrap();
        assert_eq!(finish.join().unwrap().unwrap(), "안녕!");
        task.join().unwrap();
    }
}

#[test]
fn cancellation_and_backpressure_stop_audio() {
    let live = Live(Input::default());
    let sink = live.input();
    assert_eq!(live.finish(|| true), Err(()));
    sink.push(&[0; 100]);
    assert!(sink.buffers.lock().unwrap().audio.is_empty());
    let other = Input::default();
    other.push(&vec![0; 480001]);
    assert!(other.cancelled.load(Ordering::Acquire));
    assert!(other.buffers.lock().unwrap().audio.is_empty());
}

#[test]
fn pair_conversion_keeps_duration_and_sign() {
    let v = packet(&[0, 128, 0, 0], true, false);
    assert_eq!(
        STANDARD.decode(v["audio"].as_str().unwrap()).unwrap(),
        [0, 128, 0, 192, 0, 0]
    );
    assert_eq!(
        setup()["session"]["audio"]["input"]["transcription"]["model"],
        OPENAI
    );
}
