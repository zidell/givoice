import XCTest
@testable import Givoice

final class LiveTranscriptionTests: XCTestCase {
    func testDelayedCheckpointAndTerminalContinuation() {
        var segments = LiveSegments()
        let loud = Data(repeating: 127, count: 3200)
        for index in 1...490 {
            XCTAssertEqual(segments.checkpoint(loud), index == 240 || index == 480)
        }
        XCTAssertFalse(segments.finalReply(ended: false))
        XCTAssertFalse(segments.finalReply(ended: true))
        XCTAssertTrue(segments.finalReply(ended: true))
        XCTAssertEqual(LiveEditor.continuation(written: "어제 사과를", next: "오늘 사과를, 받았다"), " 받았다")
        XCTAssertNil(LiveEditor.continuation(written: "어제 사과를", next: "오늘 사과를 사과를"))
    }

    func testCorrectionGuards() {
        let text = "🍎 사과"
        let caret = CFRange(location: 8, length: 0)
        XCTAssertTrue(LiveEditor.owns(start: 3, caret: caret, written: text, current: text))
        XCTAssertFalse(LiveEditor.owns(start: 2, caret: caret, written: text, current: text))
        XCTAssertFalse(LiveEditor.owns(start: 3, caret: caret, written: text, current: "🍎 사탕"))
        XCTAssertFalse(LiveEditor.owns(start: 3, caret: CFRange(location: 8, length: 1), written: text, current: text))
    }

    func testLiveSelectionAndCorrections() {
        var settings = Settings()
        settings.transcriptionEngine = "openai"
        XCTAssertNil(settings.liveModel)
        settings.openAIModel = "gpt-live-transcribe"
        XCTAssertEqual(settings.liveModel, settings.openAIModel)
        settings.transcriptionEngine = "groq"
        XCTAssertNil(settings.liveModel)
        settings.replacements = ["지보이스 => Givoice", "전체 ==> /all"]
        XCTAssertEqual(settings.applyingReplacements(to: "지보이스", complete: false), "Givoice")
        XCTAssertEqual(settings.applyingReplacements(to: "전체", complete: false), "전체")
        XCTAssertEqual(settings.applyingReplacements(to: "전체"), "/all")
    }

    func testPCMConversion() {
        XCTAssertEqual(LiveTranscription.resample(Data([0, 128, 0, 0])), Data([0, 128, 0, 192, 0, 0]))
    }
}
