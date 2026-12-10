import XCTest
import GivoiceAudio
@testable import Givoice

/// Simulates AVAudioRecorder: a WAV whose header has an FLLR chunk and an
/// unfinished data size grows while it is read, then the header is finalized.
final class RecordingUploadStreamTests: XCTestCase {
    private func header(dataSize: UInt32) -> Data {
        var data = Data()
        func u32(_ value: UInt32) { withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) } }
        func u16(_ value: UInt16) { withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) } }
        data.append(contentsOf: Array("RIFF".utf8)); u32(4 + 24 + 8 + 4044 + 8 + dataSize)
        data.append(contentsOf: Array("WAVEfmt ".utf8)); u32(16)
        u16(1); u16(1); u32(16_000); u32(32_000); u16(2); u16(16)
        data.append(contentsOf: Array("FLLR".utf8)); u32(4044); data.append(Data(count: 4044))
        data.append(contentsOf: Array("data".utf8)); u32(dataSize)
        return data
    }

    private func pcm(seconds: Double, amplitude: Double, seed: inout UInt64) -> Data {
        var data = Data()
        for i in 0..<Int(seconds * 16_000) {
            seed = seed &* 6364136223846793005 &+ 1442695040888963407
            let noise = Double(Int64(bitPattern: seed >> 1) % 64)
            let tone = amplitude * sin(Double(i) * 2 * .pi * 220 / 16_000) * (1 + sin(Double(i) / 800))
            let sample = Int16(clamping: Int(tone + noise))
            withUnsafeBytes(of: sample.littleEndian) { data.append(contentsOf: $0) }
        }
        return data
    }

    private func recorded(_ parts: [Data], declaredExtra: UInt32 = 0) throws -> (URL, OpaquePointer?) {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("givoice-stream-\(UUID()).wav")
        try header(dataSize: 0).write(to: url)
        let stream = try XCTUnwrap(RecordingUploadStream(url: url))
        let file = try FileHandle(forWritingTo: url)
        var total: UInt32 = 0
        for part in parts {
            try file.seekToEnd()
            // Odd split: the reader may observe a sample's first byte only.
            try file.write(contentsOf: part.prefix(part.count / 2 + 1))
            Thread.sleep(forTimeInterval: 0.3)
            try file.write(contentsOf: part.dropFirst(part.count / 2 + 1))
            total += UInt32(part.count)
        }
        try file.seek(toOffset: 0)
        try file.write(contentsOf: header(dataSize: total + declaredExtra))
        try file.close()
        return (url, stream.finish())
    }

    private func upload(_ prepare: (UnsafeMutablePointer<UnsafeMutablePointer<UInt8>?>, UnsafeMutablePointer<Int>) -> Int32)
        -> (Int32, Data) {
        var output: UnsafeMutablePointer<UInt8>?
        var size = 0
        let status = prepare(&output, &size)
        defer { gv_audio_free(output) }
        return (status, output.map { Data(bytes: $0, count: size) } ?? Data())
    }

    func testStreamMatchesFilePreparation() throws {
        var seed: UInt64 = 7
        let parts = [pcm(seconds: 3, amplitude: 0, seed: &seed), pcm(seconds: 1.5, amplitude: 6000, seed: &seed),
                     pcm(seconds: 4, amplitude: 0, seed: &seed), pcm(seconds: 1, amplitude: 4000, seed: &seed)]
        let (url, stream) = try recorded(parts)
        defer { try? FileManager.default.removeItem(at: url) }
        let streamed = upload { gv_stream_finish(try! XCTUnwrap(stream), $0, $1) }
        gv_stream_free(stream)
        let original = try Data(contentsOf: url)
        let prepared = upload { output, size in
            original.withUnsafeBytes { gv_prepare_upload($0.bindMemory(to: UInt8.self).baseAddress, $0.count, output, size) }
        }
        XCTAssertEqual(streamed.0, 3)
        XCTAssertEqual(streamed.0, prepared.0)
        XCTAssertEqual(streamed.1, prepared.1)
    }

    func testIncompleteStreamFallsBackToTheFile() throws {
        var seed: UInt64 = 9
        // The finalized header declares data the reader never saw.
        let (url, stream) = try recorded([pcm(seconds: 2, amplitude: 5000, seed: &seed)], declaredExtra: 0)
        try? FileManager.default.removeItem(at: url)
        gv_stream_free(stream)
        let (missing, rejected) = try recorded([pcm(seconds: 2, amplitude: 5000, seed: &seed)], declaredExtra: 640)
        defer { try? FileManager.default.removeItem(at: missing) }
        XCTAssertNotNil(stream)
        XCTAssertNil(rejected)
    }
}
