import XCTest
@testable import Givoice

final class LiveTranscriptionTests: XCTestCase {
    func testCursorOnlyByDefaultAndRealtimeChoices() {
        XCTAssertEqual(Settings().liveInput, "direct")
        XCTAssertEqual(TranscriptionProvider.openAI.liveModels, ["gpt-live-transcribe"])
        XCTAssertTrue(TranscriptionProvider.elevenLabs.liveModels.contains("scribe_v3_live"))
        XCTAssertTrue(TranscriptionProvider.groq.liveModels.isEmpty)
    }

    func testBubbleKeepsTheClockAtTheConfiguredAnchor() {
        XCTAssertEqual(OverlayPosition.bottomCenter.bubblePosition, .minimalBottomCenter)
        XCTAssertEqual(OverlayPosition.minimalTopRight.bubblePosition, .minimalTopRight)
        XCTAssertEqual(OverlayPosition.hidden.bubblePosition, .hidden)
    }

    func testSilentFillerRequiresASeparateTimedWord() {
        let word: [String: Any] = ["text": "응", "type": "word", "start": 10.48, "end": 10.50]
        let event: [String: Any] = ["text": "응.", "words": [word]]
        XCTAssertTrue(silentFiller("응.", event: event, quiet: 9.02, duration: 10.52))
        XCTAssertFalse(silentFiller("응.", event: event, quiet: 10.51, duration: 10.52))
        XCTAssertFalse(silentFiller("나의 대답은? 응.", event: event, quiet: 9.02, duration: 10.52))
        XCTAssertFalse(silentFiller("응.", event: [:], quiet: 9.02, duration: 10.52))
        let empty: [String: Any] = ["text": "네.", "words": [[String: Any]]()]
        XCTAssertTrue(silentFiller("네.", event: empty, quiet: 6.604, duration: 7.8))
        XCTAssertFalse(silentFiller("네.", event: empty, quiet: 0, duration: 7.8))
        for (end, expected) in [(8.15, true), (8.151, false), (8.18, false)] {
            let timed: [String: Any] = ["text": "응", "type": "word", "start": 8.0, "end": end]
            XCTAssertEqual(silentFiller("응.", event: ["text": "응.", "words": [timed]],
                                        quiet: 7.74, duration: 9.06), expected)
        }
    }

    func testTranscriptDropsEchoesFillersAndCutOffGuesses() {
        var transcript = LiveTranscript()
        transcript.hear("네")
        XCTAssertEqual(transcript.display, "")
        transcript.hear("오늘 날씨가 정말 좋습니다")
        transcript.hear("오늘")
        XCTAssertEqual(transcript.display, "오늘 날씨가 정말 좋습니다")
        transcript.commit("오늘 날씨가 정말 좋습니다.")
        transcript.hear("좋습니다")
        XCTAssertEqual(transcript.display, "오늘 날씨가 정말 좋습니다.")
        transcript.hear("산책 갈까요")
        XCTAssertEqual(transcript.display, "오늘 날씨가 정말 좋습니다. 산책 갈까요")
    }

    func testTurnsSettleInCommitOrder() {
        var transcript = LiveTranscript()
        transcript.turn("a")
        transcript.turn("b")
        transcript.done("b", "둘")
        XCTAssertEqual(transcript.stable, "")
        transcript.done("a", "하나")
        XCTAssertEqual(transcript.stable, "하나 둘")
    }

    func testTypingChangesOnlyTheDifferingEnd() {
        let change = LiveTyping.change(from: "오늘 날씨가 조", to: "오늘 날씨가 좋아요")
        XCTAssertEqual(change.erase, 1)
        XCTAssertEqual(change.append, "좋아요")
        XCTAssertEqual(LiveTyping.change(from: "abc", to: "").erase, 3)
    }

    /// Real service check: GV_LIVE_KEY, GV_LIVE_WAV (16 kHz mono PCM16).
    func testLiveService() throws {
        let environment = ProcessInfo.processInfo.environment
        guard let key = environment["GV_LIVE_KEY"], let path = environment["GV_LIVE_WAV"] else {
            throw XCTSkip("set GV_LIVE_KEY and GV_LIVE_WAV")
        }
        var settings = Settings()
        let provider = try XCTUnwrap(TranscriptionProvider(apiKey: key))
        let model = provider.liveModels[0]
        settings.transcriptionEngine = provider.code
        settings.apiKey = key
        settings.elevenLabsModel = model
        settings.openAIModel = model
        settings.language = "ko"
        XCTAssertEqual(settings.liveModel, model)
        let session = LiveTranscription(settings: settings, model: model) { text, _ in print("partial: \(text)") }
        var wav = Data(try Data(contentsOf: URL(fileURLWithPath: path)).dropFirst(44))
        wav.append(Data(count: 32000))
        while !wav.isEmpty {
            let chunk = Data(wav.prefix(3200))
            wav.removeFirst(chunk.count)
            session.append(chunk)
            Thread.sleep(forTimeInterval: 0.1)
        }
        let done = expectation(description: "transcript")
        var result: String?
        session.finish { result = $0; done.fulfill() }
        wait(for: [done], timeout: 30)
        print("result: \(result ?? "nil")")
        XCTAssertFalse((result ?? "").isEmpty)
    }
}
