use super::*;
use std::{net::TcpListener, thread};
use tungstenite::{protocol::Role, WebSocket};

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
