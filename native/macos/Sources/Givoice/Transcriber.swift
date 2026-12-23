import Foundation
import AVFoundation
import GivoiceAudio

enum TranscriptionError: LocalizedError {
    case missingKey
    case invalidResponse
    case server(Int, String)

    var errorDescription: String? {
        switch self {
        case .missingKey: return "API 키를 설정해 주세요."
        case .invalidResponse: return "전사 응답을 읽을 수 없습니다."
        case .server(let status, let message): return "전사 실패 (HTTP \(status)): \(message)"
        }
    }
}

final class Transcriber {
    private let systemSpeech = SystemSpeech()
    private var task: URLSessionUploadTask?
    private var bodyURL: URL?
    private var chunkURLs: [URL] = []
    private var preparedURL: URL?
    private var generation = UUID()

    func cancel() {
        systemSpeech.cancel()
        generation = UUID()
        task?.cancel()
        task = nil
        if let bodyURL { try? FileManager.default.removeItem(at: bodyURL) }
        bodyURL = nil
        chunkURLs.forEach { try? FileManager.default.removeItem(at: $0) }
        chunkURLs = []
        if let preparedURL { try? FileManager.default.removeItem(at: preparedURL) }
        preparedURL = nil
    }

    func transcribe(audioURL: URL, upload: RecordingUploadStream? = nil, settings: Settings,
                    completion: @escaping (Result<String, Error>) -> Void) {
        cancel()
        guard settings.engine == .system || !settings.apiKey.isEmpty else {
            completion(.failure(TranscriptionError.missingKey))
            return
        }
        guard settings.engine == .system || TranscriptionProvider(apiKey: settings.apiKey) == settings.engine.provider else {
            completion(.failure(NSError(domain: "Givoice", code: 1,
                userInfo: [NSLocalizedDescriptionKey: "선택한 엔진의 API 키를 입력해 주세요."])))
            return
        }
        let currentGeneration = generation
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            // Local system speech uses trimmed WAV only; it never needs the stream.
            let stream = settings.engine != .system ? upload?.finish() : nil
            let prepared = prepareRecording(audioURL, compress: settings.engine != .system, stream: stream)
            DispatchQueue.main.async {
                guard let self, self.generation == currentGeneration else {
                    if let url = prepared.url { try? FileManager.default.removeItem(at: url) }
                    return
                }
                if prepared.noSpeech { completion(.success("")); return }
                self.preparedURL = prepared.url
                self.transcribePrepared(audioURL: prepared.url ?? audioURL, settings: settings,
                                        generation: currentGeneration) { [weak self] result in
                    guard let self, self.generation == currentGeneration else { return }
                    if let url = self.preparedURL { try? FileManager.default.removeItem(at: url) }
                    self.preparedURL = nil
                    completion(result)
                }
            }
        }
    }

    private func transcribePrepared(audioURL: URL, settings: Settings, generation currentGeneration: UUID,
                                    completion: @escaping (Result<String, Error>) -> Void) {
        if settings.engine == .system {
            systemSpeech.transcribe(audioURL: audioURL, settings: settings) { result in
                completion(result.map(cleanText))
            }
            return
        }
        let audioSize = (try? audioURL.resourceValues(forKeys: [.fileSizeKey]).fileSize) ?? 0
        if let provider = settings.engine.provider,
           provider != .elevenLabs, audioSize > 24 * 1024 * 1024 {
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                do {
                    let chunks = try splitWAV(audioURL)
                    DispatchQueue.main.async { [weak self] in
                        guard let self, self.generation == currentGeneration else {
                            chunks.forEach { try? FileManager.default.removeItem(at: $0) }
                            return
                        }
                        self.chunkURLs = chunks
                        self.transcribeChunks(chunks, settings: settings, generation: currentGeneration,
                                              completed: [], completion: completion)
                    }
                } catch {
                    DispatchQueue.main.async { [weak self] in
                        guard let self, self.generation == currentGeneration else { return }
                        completion(.failure(error))
                    }
                }
            }
            return
        }
        transcribeOne(audioURL: audioURL, settings: settings, generation: currentGeneration,
                      completion: completion)
    }

    private func transcribeChunks(_ remaining: [URL], settings: Settings, generation: UUID,
                                  completed: [String], completion: @escaping (Result<String, Error>) -> Void) {
        guard self.generation == generation else { return }
        guard let first = remaining.first else {
            chunkURLs = []
            completion(.success(completed.filter { !$0.isEmpty }.joined(separator: " ")))
            return
        }
        transcribeOne(audioURL: first, settings: settings, generation: generation) { [weak self] result in
            guard let self, self.generation == generation else { return }
            try? FileManager.default.removeItem(at: first)
            self.chunkURLs.removeAll { $0 == first }
            switch result {
            case .success(let text):
                self.transcribeChunks(Array(remaining.dropFirst()), settings: settings,
                                      generation: generation, completed: completed + [text], completion: completion)
            case .failure(let error):
                self.chunkURLs.forEach { try? FileManager.default.removeItem(at: $0) }
                self.chunkURLs = []
                completion(.failure(error))
            }
        }
    }

    private func transcribeOne(audioURL: URL, settings: Settings, generation: UUID,
                               completion: @escaping (Result<String, Error>) -> Void) {
        guard let provider = settings.engine.provider else {
            completion(.failure(TranscriptionError.missingKey))
            return
        }
        let openAICompatible = provider == .openAI || provider == .groq
        let endpoint: String
        switch provider {
        case .openAI: endpoint = "https://api.openai.com/v1/audio/transcriptions"
        case .elevenLabs: endpoint = "https://api.elevenlabs.io/v1/speech-to-text"
        case .groq: endpoint = "https://api.groq.com/openai/v1/audio/transcriptions"
        }
        let boundary = "Givoice-\(UUID().uuidString)"
        let fields = makeFields(settings: settings, provider: provider)
        let body: URL
        do {
            body = try makeMultipartBody(audioURL: audioURL, boundary: boundary, fields: fields)
        } catch {
            completion(.failure(error))
            return
        }
        bodyURL = body
        var request = URLRequest(url: URL(string: endpoint)!)
        request.httpMethod = "POST"
        request.timeoutInterval = 60
        request.setValue("multipart/form-data; boundary=\(boundary)", forHTTPHeaderField: "Content-Type")
        if openAICompatible {
            request.setValue("Bearer \(settings.apiKey)", forHTTPHeaderField: "Authorization")
        } else {
            request.setValue(settings.apiKey, forHTTPHeaderField: "xi-api-key")
        }
        perform(request: request, body: body, attempt: 1, generation: generation,
                keyterms: openAICompatible ? settings.keyterms : [],
                completion: completion)
    }

    private func perform(request: URLRequest, body: URL, attempt: Int, generation: UUID,
                         keyterms: [String],
                         completion: @escaping (Result<String, Error>) -> Void) {
        DebugLog.shared.record("transcription request provider=\(request.url?.host ?? "unknown") attempt=\(attempt)")
        task = URLSession.shared.uploadTask(with: request, fromFile: body) { [weak self] data, response, error in
            DispatchQueue.main.async { [weak self] in
            guard let self, self.generation == generation else { return }
            if let error {
                DebugLog.shared.record("transcription transport failure attempt=\(attempt) code=\((error as NSError).code)")
                if (error as NSError).code == NSURLErrorCancelled { return }
                if attempt == 1 {
                    self.retry(request: request, body: body, generation: generation,
                               keyterms: keyterms,
                               completion: completion)
                } else {
                    self.finish(body: body, result: .failure(error), completion: completion)
                }
                return
            }
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            DebugLog.shared.record("transcription HTTP \(status) attempt=\(attempt)")
            if (status == 408 || status == 429 || (500...599).contains(status)) && attempt == 1 {
                self.retry(request: request, body: body, generation: generation,
                           keyterms: keyterms,
                           completion: completion)
                return
            }
            guard (200...299).contains(status) else {
                let message = String(data: data ?? Data(), encoding: .utf8) ?? ""
                self.finish(body: body, result: .failure(TranscriptionError.server(status, String(message.prefix(300)))), completion: completion)
                return
            }
            guard let data,
                  let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let text = json["text"] as? String else {
                if attempt == 1 {
                    self.retry(request: request, body: body, generation: generation,
                               keyterms: keyterms,
                               completion: completion)
                } else {
                    self.finish(body: body, result: .failure(TranscriptionError.invalidResponse), completion: completion)
                }
                return
            }
            let cleaned = cleanText(text)
            let transcript = isPromptEcho(cleaned, keyterms: keyterms) ? "" : cleaned
            self.finish(body: body, result: .success(transcript), completion: completion)
            }
        }
        task?.resume()
    }

    private func retry(request: URLRequest, body: URL, generation: UUID, keyterms: [String],
                       completion: @escaping (Result<String, Error>) -> Void) {
        DebugLog.shared.record("transcription retry scheduled after 1s")
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self, self.generation == generation else { return }
            self.perform(request: request, body: body, attempt: 2, generation: generation,
                         keyterms: keyterms,
                         completion: completion)
        }
    }

    private func finish(body: URL, result: Result<String, Error>,
                        completion: @escaping (Result<String, Error>) -> Void) {
        try? FileManager.default.removeItem(at: body)
        bodyURL = nil
        task = nil
        completion(result)
    }
}

func splitWAV(_ audioURL: URL, seconds: Double = 9 * 60) throws -> [URL] {
    let source = try AVAudioFile(forReading: audioURL)
    let framesPerChunk = AVAudioFramePosition(source.processingFormat.sampleRate * seconds)
    guard framesPerChunk > 0 else { throw TranscriptionError.invalidResponse }
    var output: [URL] = []
    do {
        while source.framePosition < source.length {
            let url = FileManager.default.temporaryDirectory
                .appendingPathComponent("givoice-\(UUID().uuidString)-part.wav")
            output.append(url)
            let writer = try AVAudioFile(forWriting: url, settings: source.fileFormat.settings,
                                         commonFormat: source.processingFormat.commonFormat,
                                         interleaved: source.processingFormat.isInterleaved)
            let end = min(source.length, source.framePosition + framesPerChunk)
            while source.framePosition < end {
                let count = AVAudioFrameCount(min(160_000, end - source.framePosition))
                guard let buffer = AVAudioPCMBuffer(pcmFormat: source.processingFormat,
                                                    frameCapacity: count) else {
                    throw TranscriptionError.invalidResponse
                }
                try source.read(into: buffer, frameCount: count)
                guard buffer.frameLength > 0 else { throw TranscriptionError.invalidResponse }
                try writer.write(from: buffer)
            }
        }
        return output
    } catch {
        output.forEach { try? FileManager.default.removeItem(at: $0) }
        throw error
    }
}

private func makeFields(settings: Settings, provider: TranscriptionProvider) -> [(String, String)] {
    if provider == .openAI || provider == .groq {
        let model = provider == .groq ? settings.groqModel : settings.openAIModel
        var fields = [("model", model), ("language", settings.language)]
        if !settings.keyterms.isEmpty {
            fields.append(("prompt", "고유명사 표기 참고: \(settings.keyterms.joined(separator: ", "))"))
        }
        return fields
    }
    var fields = [("model_id", settings.elevenLabsModel), ("language_code", settings.language)]
    for term in settings.keyterms { fields.append(("keyterms", term)) }
    if Settings.supportsNoVerbatim(settings.elevenLabsModel) {
        fields.append(("no_verbatim", settings.noVerbatim ? "true" : "false"))
    }
    return fields
}

private func makeMultipartBody(audioURL: URL, boundary: String,
                               fields: [(String, String)]) throws -> URL {
    let output = FileManager.default.temporaryDirectory.appendingPathComponent("givoice-\(UUID().uuidString).multipart")
    FileManager.default.createFile(atPath: output.path, contents: nil)
    let destination = try FileHandle(forWritingTo: output)
    defer { try? destination.close() }
    for (name, value) in fields {
        try destination.write(contentsOf: Data("--\(boundary)\r\nContent-Disposition: form-data; name=\"\(name)\"\r\n\r\n\(value)\r\n".utf8))
    }
    let format = audioURL.pathExtension == "webm" ? "webm" : "wav"
    try destination.write(contentsOf: Data("--\(boundary)\r\nContent-Disposition: form-data; name=\"file\"; filename=\"recording.\(format)\"\r\nContent-Type: audio/\(format)\r\n\r\n".utf8))
    let source = try FileHandle(forReadingFrom: audioURL)
    defer { try? source.close() }
    while let chunk = try source.read(upToCount: 64 * 1024), !chunk.isEmpty {
        try destination.write(contentsOf: chunk)
    }
    try destination.write(contentsOf: Data("\r\n--\(boundary)--\r\n".utf8))
    return output
}

/// stream: encoded while recording and already checked against the finished
/// WAV; consumed and freed here. Without it the saved WAV is prepared.
private func prepareRecording(_ url: URL, compress: Bool, stream: OpaquePointer?) -> (url: URL?, noSpeech: Bool) {
    let started = ProcessInfo.processInfo.systemUptime
    var output: UnsafeMutablePointer<UInt8>?
    var size = 0
    var status: Int32 = -1
    var streamed = false
    var originalCount = 0
    if let stream {
        originalCount = (try? url.resourceValues(forKeys: [.fileSizeKey]))?.fileSize ?? 0
        status = gv_stream_finish(stream, &output, &size)
        gv_stream_free(stream)
        streamed = status == 2 || status == 3
    }
    if !streamed {
        guard let original = try? Data(contentsOf: url, options: .mappedIfSafe) else { return (nil, false) }
        originalCount = original.count
        status = original.withUnsafeBytes { bytes in
            if compress {
                return gv_prepare_upload(bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count, &output, &size)
            }
            return gv_trim_wav(bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count, &output, &size)
        }
    }
    defer { gv_audio_free(output) }
    func log(_ outcome: String, upload: Int) {
        logAudioPreparation(outcome, original: originalCount, upload: upload, started: started, streamed: streamed)
    }
    if status == 2 {
        log("no_speech", upload: 0)
        return (nil, true)
    }
    guard status == 1 || status == 3, let output else {
        log(status == 0 ? "unchanged" : "fallback", upload: originalCount)
        return (nil, false)
    }
    let format = status == 3 ? "webm" : "wav"
    let temporary = FileManager.default.temporaryDirectory
        .appendingPathComponent("givoice-\(UUID().uuidString)-upload.\(format)")
    do {
        guard FileManager.default.createFile(atPath: temporary.path, contents: nil,
                                             attributes: [.posixPermissions: 0o600]) else {
            log("fallback", upload: originalCount)
            return (nil, false)
        }
        let file = try FileHandle(forWritingTo: temporary)
        defer { try? file.close() }
        try file.write(contentsOf: Data(bytes: output, count: size))
        log(status == 3 ? "compressed" : "trimmed", upload: size)
        return (temporary, false)
    } catch {
        try? FileManager.default.removeItem(at: temporary)
        log("fallback", upload: originalCount)
        return (nil, false)
    }
}

private func logAudioPreparation(_ outcome: String, original: Int, upload: Int, started: TimeInterval,
                                 streamed: Bool) {
    let elapsed = String(format: "%.3f", (ProcessInfo.processInfo.systemUptime - started) * 1000)
    DebugLog.shared.record("audio_prepare outcome=\(outcome) original_bytes=\(original) upload_bytes=\(upload) saved_bytes=\(max(0, original - upload)) processing_ms=\(elapsed) streamed=\(streamed ? 1 : 0)")
    // Same thread as the trim decision; numbers only, no audio or text.
    let voice = String(cString: gv_audio_report())
    if !voice.isEmpty { DebugLog.shared.record("audio_voice \(voice)") }
}

private func cleanText(_ text: String) -> String {
    let regex = try! NSRegularExpression(pattern: "\\[.*?\\]")
    let range = NSRange(text.startIndex..<text.endIndex, in: text)
    let stripped = regex.stringByReplacingMatches(in: text, range: range, withTemplate: "")
    return stripped.split(whereSeparator: { $0.isWhitespace }).joined(separator: " ")
}

private func isPromptEcho(_ text: String, keyterms: [String]) -> Bool {
    guard !keyterms.isEmpty else { return false }
    let terms = keyterms.joined(separator: ", ")
    let candidate = text.trimmingCharacters(in: .whitespacesAndNewlines)
        .trimmingCharacters(in: CharacterSet(charactersIn: ".。! "))
    return candidate == "이 녹음에는 다음 용어가 포함됩니다: \(terms)"
        || candidate == "고유명사 표기 참고: \(terms)"
}
