import XCTest
@testable import Givoice

final class LiveTranscriptionTests: XCTestCase {
    func testCaptionDeleteSurvivesLateFinal() {
        var caption = CaptionEdit()
        caption.show("오늘 날씨👩‍💻")
        caption.deleteLast()
        XCTAssertEqual(caption.line, "오늘 날씨")
        caption.deleteLast()
        XCTAssertEqual(caption.applying(to: "오늘 날씨. 다시"), "오늘 날 다시")
    }

    func testCursorOnlyByDefaultAndRealtimeChoices() {
        XCTAssertEqual(Settings().liveInput, "direct")
        XCTAssertEqual(TranscriptionProvider.openAI.liveModels, ["gpt-live-transcribe"])
        XCTAssertTrue(TranscriptionProvider.elevenLabs.liveModels.contains("scribe_v3_live"))
        XCTAssertTrue(TranscriptionProvider.groq.liveModels.isEmpty)
    }

    func testBubbleReservesSpaceForConfiguredWidgetStyle() {
        let regular = OverlayPosition.bottomCenter
        XCTAssertEqual(regular.captionLead, 40)
        XCTAssertEqual(regular.captionWidth, 468)
        XCTAssertEqual(regular.captionTail, 62)
        let mini = OverlayPosition.minimalTopRight
        XCTAssertEqual(mini.captionLead, 74)
        XCTAssertEqual(mini.captionWidth, 379)
        XCTAssertEqual(mini.captionTail, 12)
    }

    func testLastWordUsesAlignmentAndRecordedSpeechOnly() {
        var speech = [UInt8](repeating: 0, count: 100)
        speech[40] = 1
        let text = "질문? 음성."
        func check(_ words: [[String: Any]]) -> String {
            checkedText(text, event: ["text": text, "words": words], speech: speech)
        }
        XCTAssertEqual(check([]), "질문?")
        XCTAssertEqual(check([["type": "word", "text": "음성"]]), "질문?")
        XCTAssertEqual(check([["type": "word", "text": "질문?"]]), "질문?")
        XCTAssertEqual(check([["type": "word", "text": "음성", "start": 1.0, "end": 1.9]]), "질문?")
        XCTAssertEqual(check([["type": "word", "text": "음성", "start": 0.8, "end": 0.81]]), text)
        XCTAssertEqual(checkedText(text, event: nil, speech: speech), text)
    }

    func testTranscriptDropsEchoesAndCutOffGuesses() {
        var transcript = LiveTranscript()
        transcript.hear("네")
        XCTAssertEqual(transcript.display, "네")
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
