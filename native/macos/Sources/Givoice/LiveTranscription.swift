import Foundation

extension TranscriptionProvider {
    var liveModels: [String] {
        switch self {
        case .openAI: return ["gpt-live-transcribe"]
        case .elevenLabs: return ["scribe_v3_live", "scribe_v2_realtime"]
        case .groq: return []
        }
    }
}

extension Settings {
    var liveModel: String? {
        guard let provider = engine.provider else { return nil }
        let model = provider == .openAI ? openAIModel : elevenLabsModel
        return provider.liveModels.contains(model) ? model : nil
    }
}

struct LiveSegments {
    private var bytes = 0
    private var pending = 0

    mutating func checkpoint(_ pcm: Data) -> Bool {
        bytes += pcm.count
        guard bytes >= 20 * 32000 else { return false }
        if bytes < 24 * 32000 {
            let samples = [UInt8](pcm)
            for i in stride(from: 0, to: samples.count - 1, by: 2) {
                let sample = Int16(bitPattern: UInt16(samples[i]) | UInt16(samples[i + 1]) << 8)
                if abs(Int(sample)) > 512 { return false }
            }
        }
        bytes = 0
        pending += 1
        return true
    }

    mutating func finalReply(ended: Bool) -> Bool {
        if pending > 0 {
            pending -= 1
            return false
        }
        bytes = 0
        return ended
    }
}

// All socket state, including the last uncommitted audio block, lives on queue.
final class LiveTranscription {
    private let queue = DispatchQueue(label: "Givoice.live")
    private let socket: URLSessionWebSocketTask
    private let openAI: Bool
    private let partial: (String, Bool) -> Void
    private let failed: () -> Void
    private var pending = Data()
    private var ready = false
    private var stopped = false
    private var sending = false
    private var committed = false
    private var segments = LiveSegments()
    private var stable = ""
    private var delta = ""
    private var completion: ((Result<String, Error>) -> Void)?

    init(settings: Settings, model: String, partial: @escaping (String, Bool) -> Void, failed: @escaping () -> Void) {
        self.partial = partial
        self.failed = failed
        openAI = settings.engine == .openai
        var endpoint = "wss://api.openai.com/v1/realtime?intent=transcription"
        if !openAI {
            endpoint = "wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id=\(model)&audio_format=pcm_16000&commit_strategy=manual"
            if settings.language.range(of: "^[a-zA-Z]{2,3}$", options: .regularExpression) != nil {
                endpoint += "&language_code=" + settings.language
            }
        }
        var request = URLRequest(url: URL(string: endpoint)!)
        request.setValue(openAI ? "Bearer " + settings.apiKey : settings.apiKey,
                         forHTTPHeaderField: openAI ? "Authorization" : "xi-api-key")
        socket = URLSession.shared.webSocketTask(with: request)
        socket.resume()
        queue.async { [weak self] in
            guard let self else { return }
            self.receive()
            if self.openAI {
                let input: [String: Any] = ["format": ["type": "audio/pcm", "rate": 24000] as [String: Any],
                    "transcription": ["model": model], "turn_detection": NSNull()]
                self.send(["type": "session.update", "session": ["type": "transcription",
                    "audio": ["input": input]] as [String: Any]])
            }
        }
        queue.asyncAfter(deadline: .now() + 15) { [weak self] in
            if self?.ready == false { self?.fail() }
        }
    }

    deinit { socket.cancel(with: .goingAway, reason: nil) }

    func append(_ bytes: Data) {
        queue.async { [weak self] in
            guard let self, !self.stopped else { return }
            self.pending.append(bytes)
            if self.pending.count > 480000 { self.fail() } else { self.flush() }
        }
    }

    func finish(_ completion: @escaping (Result<String, Error>) -> Void) {
        queue.async {
            if self.stopped { completion(.failure(TranscriptionError.invalidResponse)); return }
            self.completion = completion
            self.flush()
        }
        queue.asyncAfter(deadline: .now() + 20) { [weak self] in self?.fail() }
    }

    func cancel() {
        queue.async { self.stopped = true; self.socket.cancel(with: .goingAway, reason: nil) }
    }

    private func fail() {
        guard !stopped else { return }
        stopped = true
        socket.cancel(with: .goingAway, reason: nil)
        if let completion { completion(.failure(TranscriptionError.invalidResponse)) }
        else { DispatchQueue.main.async(execute: failed) }
    }

    static func resample(_ pcm: Data) -> Data {
        let bytes = [UInt8](pcm)
        var result = Data(capacity: bytes.count * 3 / 2)
        for i in stride(from: 0, to: bytes.count - bytes.count % 4, by: 4) {
            let a = Int16(bitPattern: UInt16(bytes[i]) | UInt16(bytes[i + 1]) << 8)
            let b = Int16(bitPattern: UInt16(bytes[i + 2]) | UInt16(bytes[i + 3]) << 8)
            for sample in [a, Int16((Int(a) + Int(b)) / 2), b] {
                result.append(UInt8(truncatingIfNeeded: sample))
                result.append(UInt8(truncatingIfNeeded: sample >> 8))
            }
        }
        if bytes.count % 4 == 2 { result.append(contentsOf: bytes.suffix(2)) }
        return result
    }

    private func flush() {
        guard ready, !sending, !stopped, !committed else { return }
        if pending.isEmpty {
            if completion != nil && openAI {
                committed = true
                send(["type": "input_audio_buffer.commit"])
            }
            return
        }
        guard pending.count > 3200 || completion != nil else { return }
        let bytes = Data(pending.prefix(3200))
        pending.removeFirst(bytes.count)
        if openAI {
            send(["type": "input_audio_buffer.append", "audio": Self.resample(bytes).base64EncodedString()])
        } else {
            committed = pending.isEmpty && completion != nil
            let checkpoint = completion == nil && segments.checkpoint(bytes)
            send(["message_type": "input_audio_chunk", "audio_base_64": bytes.base64EncodedString(),
                  "sample_rate": 16000, "commit": committed || checkpoint])
        }
    }

    private func send(_ object: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: object) else { fail(); return }
        sending = true
        socket.send(.string(String(decoding: data, as: UTF8.self))) { [weak self] error in
            self?.queue.async { [weak self] in
                guard let self else { return }
                self.sending = false
                if error != nil { self.fail() } else { self.flush() }
            }
        }
    }

    private func receive() {
        socket.receive { [weak self] result in
            self?.queue.async { [weak self] in
                guard let self, !self.stopped else { return }
                guard case .success(.string(let message)) = result,
                      let event = try? JSONSerialization.jsonObject(with: Data(message.utf8)) as? [String: Any],
                      let kind = event[self.openAI ? "type" : "message_type"] as? String else {
                    self.fail(); return
                }
                self.handle(kind, event)
                if !self.stopped { self.receive() }
            }
        }
    }

    private func handle(_ kind: String, _ event: [String: Any]) {
        switch kind {
        case "session.updated", "transcription_session.updated", "session_started":
            ready = true
            flush()
        case "conversation.item.input_audio_transcription.delta":
            delta += event["delta"] as? String ?? ""
            partial(stable + delta, false)
        case "partial_transcript":
            if let value = event["text"] as? String, !value.isEmpty { partial(stable + value, false) }
        case "committed_transcript", "conversation.item.input_audio_transcription.completed":
            guard let text = event[openAI ? "transcript" : "text"] as? String else { fail(); return }
            stable += text.trimmingCharacters(in: .whitespacesAndNewlines)
            if segments.finalReply(ended: committed), let completion {
                stopped = true
                socket.cancel(with: .normalClosure, reason: nil)
                completion(.success(cleanText(stable)))
            } else {
                if !stable.isEmpty && !stable.hasSuffix(" ") { stable += " " }
                delta = ""
                partial(stable, true)
            }
        default:
            if kind.contains("error") || kind.hasSuffix(".failed") || event["error"] is String { fail() }
        }
    }
}
