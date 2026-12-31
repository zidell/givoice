import Foundation
import GivoiceAudio

/// Feeds the shared C upload stream while AVAudioRecorder writes its WAV, so
/// stopping only assembles the upload instead of encoding the whole recording.
/// The recorder keeps owning the file; this only reads bytes it has appended.
/// Any mismatch disables the stream and the saved WAV is prepared as before.
final class RecordingUploadStream {
    private let url: URL
    private let queue = DispatchQueue(label: "Givoice.upload-stream")
    private var timer: DispatchSourceTimer?
    private var stream: OpaquePointer?
    private var dataOffset: UInt64?
    private var consumed: UInt64 = 0

    private let live: LiveTranscription?

    init?(url: URL, live: LiveTranscription? = nil) {
        self.live = live
        guard let stream = gv_stream_new() else { return nil }
        self.url = url
        self.stream = stream
        let timer = DispatchSource.makeTimerSource(queue: queue)
        let interval = live == nil ? 0.25 : 0.1
        timer.schedule(deadline: .now() + interval, repeating: interval, leeway: .milliseconds(25))
        timer.setEventHandler { [weak self] in self?.readAppended(limit: nil) }
        self.timer = timer
        timer.resume()
    }

    deinit {
        timer?.cancel()
        if let stream { gv_stream_free(stream) }
    }

    /// Call after the recorder has stopped and closed the file. Returns the
    /// stream only if it consumed exactly the finished WAV's data chunk; the
    /// caller then owns it and must free it with gv_stream_free().
    func finish() -> OpaquePointer? {
        queue.sync {
            timer?.cancel()
            timer = nil
            guard let (offset, size) = Self.dataChunk(of: url, finished: true),
                  dataOffset == nil || dataOffset == offset else { return discard() }
            dataOffset = offset
            readAppended(limit: size)
            guard let stream, consumed == size, UInt64(gv_stream_samples(stream)) * 2 == size else {
                return discard()
            }
            self.stream = nil
            return stream
        }
    }

    /// Sends the rest of the recording to the realtime session.
    func finishLive() -> Bool {
        guard let stream = finish() else { return false }
        let count = (gv_stream_samples(stream) + 319) / 320
        var speech = [UInt8](repeating: 0, count: count)
        if gv_stream_speech_map(stream, &speech, count) == count { live?.setSpeech(speech) }
        gv_stream_free(stream)
        return true
    }

    private func discard() -> OpaquePointer? {
        if let stream { gv_stream_free(stream) }
        stream = nil
        return nil
    }

    private func readAppended(limit: UInt64?) {
        guard stream != nil else { return }
        if dataOffset == nil {
            guard let (offset, _) = Self.dataChunk(of: url, finished: false) else { return }
            dataOffset = offset
        }
        guard let dataOffset, let file = try? FileHandle(forReadingFrom: url) else { return }
        defer { try? file.close() }
        do {
            try file.seek(toOffset: dataOffset + consumed)
            while true {
                var count = 256 * 1024
                if let limit { count = Int(min(UInt64(count), limit - consumed)) }
                guard count > 0, let chunk = try file.read(upToCount: count), !chunk.isEmpty else { break }
                live?.append(chunk)
                let pushed = chunk.withUnsafeBytes { bytes in
                    gv_stream_push(stream, bytes.bindMemory(to: UInt8.self).baseAddress, bytes.count)
                }
                if pushed != 0 { _ = discard(); return }
                consumed += UInt64(chunk.count)
            }
        } catch {
            DebugLog.shared.record("upload stream read failed type=\(type(of: error))")
            _ = discard()
        }
    }

    /// Offset and size of the 16 kHz mono PCM16 data chunk. While recording the
    /// size field is not final, so only chunks before data are trusted.
    static func dataChunk(of url: URL, finished: Bool) -> (UInt64, UInt64)? {
        guard let file = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? file.close() }
        guard let header = try? file.read(upToCount: 64 * 1024), header.count >= 12,
              header.prefix(4) == Data("RIFF".utf8), header[8..<12] == Data("WAVE".utf8) else { return nil }
        func le32(_ at: Int) -> UInt32 {
            UInt32(header[at]) | UInt32(header[at + 1]) << 8 | UInt32(header[at + 2]) << 16 | UInt32(header[at + 3]) << 24
        }
        func le16(_ at: Int) -> UInt16 { UInt16(header[at]) | UInt16(header[at + 1]) << 8 }
        var position = 12
        var validFormat = false
        while position + 8 <= header.count {
            let id = header[position..<position + 4]
            let size = Int(le32(position + 4))
            let start = position + 8
            if id == Data("data".utf8) {
                guard validFormat else { return nil }
                if !finished { return (UInt64(start), 0) }
                let fileSize = (try? file.seekToEnd()) ?? 0
                guard UInt64(start) + UInt64(size) <= fileSize, size % 2 == 0 else { return nil }
                return (UInt64(start), UInt64(size))
            }
            if id == Data("fmt ".utf8) {
                guard size >= 16, start + 16 <= header.count else { return nil }
                let tag = le16(start)
                validFormat = (tag == 1 || tag == 0xfffe) && le16(start + 2) == 1 &&
                    le32(start + 4) == 16_000 && le16(start + 14) == 16
            }
            position = start + size + (size & 1)
        }
        return nil
    }
}
