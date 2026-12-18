import XCTest
@testable import Givoice

final class KeyPreviewTests: XCTestCase {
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
