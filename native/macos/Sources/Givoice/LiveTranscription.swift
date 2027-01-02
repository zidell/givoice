import Foundation

// A backspace fixes the prefix the user actually saw. Only subsequent
// speech can extend it, even when the recognizer revises its last words.
struct CaptionEdit {
    private var source = ""
    private var kept = ""
    private(set) var raw = ""
    var line: String { applying(to: raw) }

    mutating func show(_ text: String) { raw = text }

    mutating func deleteLast() {
        let visible = line
        guard !visible.isEmpty else { return }
        kept = String(visible.dropLast())
        source = raw
    }

    func applying(to text: String) -> String {
        guard !source.isEmpty else { return text }
        let tail: String
        if text.hasPrefix(source) {
            tail = String(text.dropFirst(source.count).drop(while: { ".,!?。！？…".contains($0) }))
        } else {
            let count = source.split(whereSeparator: \.isWhitespace).count
            let rest = text.split(whereSeparator: \.isWhitespace).dropFirst(count)
            tail = rest.isEmpty ? "" : " " + rest.joined(separator: " ")
        }
        return kept + (kept.last?.isWhitespace != false ? String(tail.drop(while: \.isWhitespace)) : tail)
    }
}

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
        guard let provider = engine.provider, TranscriptionProvider(apiKey: apiKey) == provider else { return nil }
        let model = provider == .openAI ? openAIModel : elevenLabsModel
        return provider.liveModels.contains(model) ? model : nil
    }

    /// Models for sending the finished recording when the realtime session fails.
    var usingFileModels: Settings {
        var copy = self
        if TranscriptionProvider.openAI.liveModels.contains(openAIModel) { copy.openAIModel = "gpt-4o-mini-transcribe" }
        if TranscriptionProvider.elevenLabs.liveModels.contains(elevenLabsModel) { copy.elevenLabsModel = "scribe_v3" }
        return copy
    }
}

private func letters(_ text: String) -> String { text.filter { $0.isLetter || $0.isNumber } }
// Match the final Scribe word to the original 20 ms speech frames.
func checkedText(_ text: String, event: [String: Any]?, speech: [UInt8]) -> String {
    guard let words = event?["words"] as? [[String: Any]],
          let segment = (event?["text"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
          text.hasSuffix(segment), let tail = segment.split(whereSeparator: \.isWhitespace).last else { return text }
    let token = letters(String(tail))
    if token.isEmpty { return text }
    let before = String(text.dropLast(tail.count)).trimmingCharacters(in: .whitespacesAndNewlines)
    guard let word = words.last(where: { $0["type"] as? String == "word" }) else { return before }
    if letters(word["text"] as? String ?? "") != token {
        let aligned = words.compactMap { $0["text"] as? String }.joined()
        return letters(aligned) == letters(String(segment.dropLast(tail.count))) ? before : text
    }
    guard let start = word["start"] as? Double, let end = word["end"] as? Double,
          start.isFinite, end.isFinite, start >= 0, end > start else { return before }
    if speech.isEmpty || end * 50 > Double(speech.count) + 1e-8 { return text }
    let from = Int(start * 50), to = min(Int(ceil(end * 50)), speech.count)
    return speech[from..<to].contains(1) ? text : before
}

private func joined(_ a: String, _ b: String) -> String {
    let next = b.trimmingCharacters(in: .whitespacesAndNewlines)
    if next.isEmpty { return a }
    return a.isEmpty ? next : a + " " + next
}

/// Tells speech from the room's noise; the same detector as the other apps.
struct LiveVoice {
    private var floor = 0.0
    private var loudRun = 0
    private var quiet = 0
    private(set) var fresh = false
    private(set) var bytes = 0

    mutating func feed(_ pcm: Data) {
        let samples = pcm.count / 2
        guard samples > 0 else { return }
        var sum = 0.0
        var index = pcm.startIndex
        for _ in 0..<samples {
            let value = Double(Int16(bitPattern: UInt16(pcm[index]) | UInt16(pcm[index + 1]) << 8))
            sum += value * value
            index += 2
        }
        let level = (sum / Double(samples)).squareRoot()
        floor = bytes == 0 && floor == 0 ? level : min(level, max(floor, 20) * 1.005)
        bytes += pcm.count
        if level > max(floor * 2, 150) {
            loudRun += 1
            // A single loud packet is a click, not a word.
            if loudRun >= 2 {
                quiet = 0
                fresh = true
            }
        } else {
            loudRun = 0
            quiet += 1
        }
    }

    var paused: Bool { fresh && quiet >= 10 }
    var listening: Bool { fresh && quiet < 20 }

    /// A segment ended. Speech that has already resumed stays pending.
    mutating func committed() {
        if quiet >= 8 { fresh = false }
        bytes = 0
    }
}

/// Turns service events into the text shown while recording.
struct LiveTranscript {
    private struct Item {
        let id: String
        var delta = ""
        var done: String?
    }

    private(set) var stable = ""
    private(set) var interim = ""
    private var items: [Item] = []
    private(set) var settled = 0
    private var echo = ""

    // Scribe re-sends the last words of a committed segment as new interim text.
    mutating func hear(_ partial: String) {
        let heard = letters(partial)
        let tail = String(echo.suffix(heard.count + 6))
        let shown = letters(interim).count
        // Long segments alternate with cut-off guesses; keep the fuller one.
        if heard.count + 6 < shown { return }
        interim = ""
        if !heard.isEmpty && !tail.contains(heard) {
            echo = ""
            interim = partial.trimmingCharacters(in: .whitespacesAndNewlines)
        }
    }

    mutating func commit(_ text: String) {
        stable = joined(stable, text)
        if !letters(text).isEmpty { echo = letters(text) }
        interim = ""
    }

    @discardableResult
    mutating func turn(_ id: String) -> Int {
        if let index = items.firstIndex(where: { $0.id == id }) { return index }
        items.append(Item(id: id))
        return items.count - 1
    }

    mutating func delta(_ id: String, _ text: String) {
        let index = turn(id)
        items[index].delta += text
    }

    mutating func done(_ id: String, _ text: String) {
        let index = turn(id)
        items[index].done = text
        while settled < items.count, let next = items[settled].done {
            stable = joined(stable, next)
            settled += 1
        }
    }

    var pending: Bool {
        !interim.isEmpty || items.dropFirst(settled).contains { $0.done != nil || !$0.delta.isEmpty }
    }

    var display: String {
        joined(items.dropFirst(settled).reduce(stable) { joined($0, $1.done ?? $1.delta) }, interim)
    }
}

/// One realtime session. All state lives on `queue`.
final class LiveTranscription {
    private static let packet = 3200
    private let queue = DispatchQueue(label: "Givoice.live")
    private let socket: URLSessionWebSocketTask
    private let openAI: Bool
    private let partial: (String, String) -> Void
    private var audio = Data()
    private var heard = Data()
    private var voice = LiveVoice()
    private var pause = LiveVoice()
    private var transcript = LiveTranscript()
    private var ready = false
    private var ended = false
    private var sentEnd = false
    private var failed = false
    private var commits = 0
    private var endedAt: TimeInterval = 0
    private var settleAt: TimeInterval = 0
    private var speech = [UInt8]()
    private var lastCommit = ""
    private var timestamps: [String: Any]?

    func setSpeech(_ frames: [UInt8]) {
        queue.async { self.speech = frames }
    }
    private var shown = ""
    private var shownStable = ""
    private var completion: ((String?) -> Void)?
    private var timer: DispatchSourceTimer?

    static func request(settings: Settings, model: String) -> URLRequest {
        let openAI = settings.engine.provider == .openAI
        var endpoint = "wss://api.openai.com/v1/realtime?intent=transcription"
        if !openAI {
            endpoint = "wss://api.elevenlabs.io/v1/speech-to-text/realtime?model_id=\(model)" +
                "&audio_format=pcm_16000&commit_strategy=vad&vad_silence_threshold_secs=1.0&include_timestamps=true"
            if settings.noVerbatim { endpoint += "&no_verbatim=true" }
            if let code = language(settings.language) { endpoint += "&language_code=" + code }
            // Realtime limits: 100 terms and 1000 characters in total.
            var total = 0
            let safe = CharacterSet(charactersIn: "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~")
            for word in words(settings).prefix(100) {
                total += word.count
                if total > 1000 { break }
                endpoint += "&keyterms=" + (word.addingPercentEncoding(withAllowedCharacters: safe) ?? "")
            }
        }
        var request = URLRequest(url: URL(string: endpoint)!)
        request.setValue(openAI ? "Bearer " + settings.apiKey : settings.apiKey,
                         forHTTPHeaderField: openAI ? "Authorization" : "xi-api-key")
        return request
    }

    private static func language(_ code: String) -> String? {
        code.range(of: "^[a-zA-Z]{2,3}$", options: .regularExpression) != nil ? code : nil
    }

    private static func words(_ settings: Settings) -> [String] {
        settings.keyterms.map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty && !$0.contains("<") && !$0.contains(">") }
    }

    init(settings: Settings, model: String, partial: @escaping (String, String) -> Void) {
        self.partial = partial
        openAI = settings.engine.provider == .openAI
        socket = URLSession.shared.webSocketTask(with: Self.request(settings: settings, model: model))
        socket.resume()
        queue.async { [weak self] in
            guard let self else { return }
            self.receive()
            guard self.openAI else { return }
            var transcription: [String: Any] = ["model": model]
            if let code = Self.language(settings.language) { transcription["languages"] = [code] }
            let keywords = Self.words(settings)
            if !keywords.isEmpty { transcription["keywords"] = keywords }
            let input: [String: Any] = ["format": ["type": "audio/pcm", "rate": 24000] as [String: Any],
                                        "turn_detection": NSNull(), "transcription": transcription]
            self.send(["type": "session.update", "session": ["type": "transcription",
                       "audio": ["input": input]] as [String: Any]])
        }
        // The connection never became ready.
        queue.asyncAfter(deadline: .now() + 12) { [weak self] in
            if let self, !self.ready { self.fail() }
        }
    }

    deinit { socket.cancel(with: .goingAway, reason: nil) }

    /// 16 kHz mono PCM16 appended to the recording.
    func append(_ data: Data) {
        queue.async { self.push(data) }
    }

    /// Calls back with the whole transcript, or nil to send the recording instead.
    func finish(_ completion: @escaping (String?) -> Void) {
        queue.async {
            self.completion = completion
            self.ended = true
            if self.failed { return self.deliver(nil) }
            self.flush()
            let timer = DispatchSource.makeTimerSource(queue: self.queue)
            let deadline = ProcessInfo.processInfo.systemUptime + 25
            timer.schedule(deadline: .now() + 0.02, repeating: 0.02)
            timer.setEventHandler { self.poll(deadline: deadline) }
            self.timer = timer
            timer.resume()
        }
    }

    func cancel() {
        queue.async {
            self.completion = nil
            self.fail()
        }
    }

    private func deliver(_ text: String?) {
        timer?.cancel()
        timer = nil
        let done = completion
        completion = nil
        done?(text)
    }

    private func fail() {
        failed = true
        audio = Data()
        socket.cancel(with: .goingAway, reason: nil)
        deliver(nil)
    }

    private func poll(deadline: TimeInterval) {
        let now = ProcessInfo.processInfo.systemUptime
        if sentEnd {
            let complete = openAI ? transcript.settled >= commits
                : (settleAt != 0 && now - settleAt >= 0.5) ||
                    // Nothing was left to commit after the server's own VAD.
                    (now - endedAt >= 6 && transcript.interim.isEmpty)
            if complete {
                socket.cancel(with: .normalClosure, reason: nil)
                return deliver(checkedText(transcript.stable, event: timestamps, speech: speech))
            }
        }
        if now > deadline { fail() }
    }

    private func send(_ message: [String: Any]) {
        guard !failed, let data = try? JSONSerialization.data(withJSONObject: message),
              let text = String(data: data, encoding: .utf8) else { return }
        socket.send(.string(text)) { [weak self] error in
            if error != nil { self?.queue.async { self?.fail() } }
        }
    }

    private func commit() {
        send(["type": "input_audio_buffer.commit"])
        commits += 1
    }

    private func push(_ data: Data) {
        guard !failed, !sentEnd else { return }
        // 30 s of backlog means the connection cannot keep up.
        if audio.count + data.count > 960_000 { return fail() }
        audio.append(data)
        heard.append(data)
        var fed = false
        while heard.count >= Self.packet {
            voice.feed(Data(heard.prefix(Self.packet)))
            heard.removeFirst(Self.packet)
            fed = true
        }
        if fed { show() }
        flush()
    }

    // OpenAI accepts 24 kHz only: two input samples become three.
    private static func upsample(_ pcm: Data) -> Data {
        let bytes = [UInt8](pcm)
        var out = Data()
        func read(_ i: Int) -> Int { Int(Int16(bitPattern: UInt16(bytes[i]) | UInt16(bytes[i + 1]) << 8)) }
        func write(_ value: Int) {
            out.append(UInt8(truncatingIfNeeded: value))
            out.append(UInt8(truncatingIfNeeded: value >> 8))
        }
        var i = 0
        while i + 4 <= bytes.count {
            let a = read(i), b = read(i + 2)
            write(a); write((a + b) / 2); write(b)
            i += 4
        }
        if i + 2 <= bytes.count { write(read(i)) }
        return out
    }

    private func flush() {
        guard ready, !sentEnd, !failed else { return }
        // Hold the last block back so the final message is never empty.
        while !audio.isEmpty && (ended || audio.count > Self.packet) {
            let chunk = Data(audio.prefix(Self.packet))
            audio.removeFirst(chunk.count)
            if openAI {
                send(["type": "input_audio_buffer.append", "audio": Self.upsample(chunk).base64EncodedString()])
                pause.feed(chunk)
                if pause.paused {
                    commit()
                    pause.committed()
                }
            } else {
                send(["message_type": "input_audio_chunk", "audio_base_64": chunk.base64EncodedString(),
                      "sample_rate": 16000, "commit": ended && audio.isEmpty])
            }
        }
        if ended {
            sentEnd = true
            endedAt = ProcessInfo.processInfo.systemUptime
            // Committing less than 100 ms, or only silence, is rejected or wasted.
            if openAI && (commits == 0 || pause.fresh) && pause.bytes >= Self.packet { commit() }
        }
    }

    // Trailing dots mean speech is being heard that has no text yet.
    private func show() {
        // Defer a late commit until its timestamp check or final delivery.
        if !openAI && sentEnd { return }
        var text = transcript.display
        if !transcript.pending && voice.listening { text = joined(text, "...") }
        if text != shown || transcript.stable != shownStable {
            shown = text
            shownStable = transcript.stable
            partial(text, shownStable)
        }
    }

    private func receive() {
        socket.receive { [weak self] result in
            guard let self else { return }
            self.queue.async {
                guard !self.failed else { return }
                switch result {
                case .success(.string(let text)):
                    self.handle(text)
                    self.receive()
                case .success:
                    self.receive()
                case .failure:
                    // A close after the last commit leaves the committed text complete.
                    if !(self.sentEnd && self.settleAt != 0) { self.fail() }
                }
            }
        }
    }

    private func handle(_ message: String) {
        guard let event = (try? JSONSerialization.jsonObject(with: Data(message.utf8))) as? [String: Any],
              let kind = event[openAI ? "type" : "message_type"] as? String else { return fail() }
        let id = event["item_id"] as? String ?? ""
        let now = ProcessInfo.processInfo.systemUptime
        switch kind {
        case "session.updated", "transcription_session.updated", "session_started":
            ready = true
            flush()
            return
        case "input_audio_buffer.committed":
            transcript.turn(id)
            return
        case "conversation.item.input_audio_transcription.delta":
            guard let delta = event["delta"] as? String else { return fail() }
            transcript.delta(id, delta)
        case "conversation.item.input_audio_transcription.completed":
            guard let text = event["transcript"] as? String else { return fail() }
            transcript.done(id, text)
        case "partial_transcript":
            guard let text = event["text"] as? String else { return fail() }
            // Require fresh voice activity to start a new partial.
            if !transcript.interim.isEmpty || voice.fresh { transcript.hear(text) }
            if !transcript.interim.isEmpty { settleAt = 0 }
        case "committed_transcript":
            guard let text = event["text"] as? String else { return fail() }
            if !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                timestamps = nil
                lastCommit = text
            }
            transcript.commit(text)
            voice.committed()
            if sentEnd { settleAt = now }
        case "committed_transcript_with_timestamps":
            if event["text"] as? String == lastCommit { timestamps = event }
            return
        default:
            // Too little audio for the last commit: the committed text is complete.
            if sentEnd && (kind == "commit_throttled" || kind == "insufficient_audio_activity") {
                settleAt = now
            } else if kind.contains("error") || kind.hasSuffix(".failed") ||
                        (event["error"] != nil && !(event["error"] is NSNull)) {
                fail()
            }
            return
        }
        show()
    }
}
