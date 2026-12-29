import XCTest
@testable import Givoice

final class LiveTranscriptionTests: XCTestCase {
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
