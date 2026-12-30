import XCTest
@testable import Givoice

final class KeyPreviewTests: XCTestCase {
    func testWholeUtteranceAliases() {
        var fuzzy = Settings()
        fuzzy.replacements = ["취소 ==> cancel"]
        fuzzy.commandSimilarity = 75
        XCTAssertEqual(fuzzy.applyingReplacements(to: "취쇼"), "cancel")
        XCTAssertEqual(fuzzy.applyingReplacements(to: "취쇼", complete: false), "취쇼")
        fuzzy.commandSimilarity = 76
        XCTAssertEqual(fuzzy.applyingReplacements(to: "취쇼"), "취쇼")
        var settings = Settings()
        settings.replacements = ["클리어 => 일반","지워 => 클리어","/clear => other","클리어, clear ==> /clear","clear ==> /second","a,b => x,y"]
        XCTAssertEqual(settings.replacements.compactMap { Settings.Rule($0)?.encoded }, settings.replacements)
        XCTAssertEqual(settings.applyingReplacements(to: " Clear?! "), "/clear")
        XCTAssertEqual(settings.applyingReplacements(to: "“클리어。”"), "/clear")
        XCTAssertEqual(settings.applyingReplacements(to: "클리어 해줘"), "일반 해줘")
        XCTAssertEqual(settings.applyingReplacements(to: "지워"), "클리어")
        XCTAssertEqual(settings.applyingReplacements(to: "!?"), "!?")
        XCTAssertEqual(settings.applyingReplacements(to: "a,b"), "x,y")
        XCTAssertEqual(settings.applyingReplacements(to: "a"), "a")
        XCTAssertEqual(settings.applyingReplacements(to: "clear all"), "clear all")
    }

    @MainActor
    func testSavedKeyNeverEntersEditor() async {
        let saved = "0123456789ABCabcdefghij"
        let initial = SettingsDialog.keyPresentation(saved: saved, draft: nil)
        XCTAssertEqual(initial.text, "")
        XCTAssertEqual(initial.placeholder, "0123456789***abcdefghij")
        XCTAssertEqual(SettingsDialog.keyPresentation(saved: saved, draft: "replacement").text, "replacement")
        XCTAssertEqual(SettingsDialog.keyPresentation(saved: saved, draft: "").text, "")
    }

    @MainActor
    func testMasking() async {
        XCTAssertEqual(SettingsDialog.maskedAPIKey(""), "")
        XCTAssertEqual(SettingsDialog.maskedAPIKey("0123456789abcdefghij"), String(repeating: "*", count: 20))
        XCTAssertEqual(SettingsDialog.maskedAPIKey("0123456789ABCabcdefghij"), "0123456789***abcdefghij")
    }
}
