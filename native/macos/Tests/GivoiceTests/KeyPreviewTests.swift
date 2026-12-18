import XCTest
@testable import Givoice

final class KeyPreviewTests: XCTestCase {
    @MainActor
    func testMasking() async {
        XCTAssertEqual(SettingsDialog.maskedAPIKey(""), "")
        XCTAssertEqual(SettingsDialog.maskedAPIKey("0123456789abcdefghij"), String(repeating: "*", count: 20))
        XCTAssertEqual(SettingsDialog.maskedAPIKey("0123456789ABCabcdefghij"), "0123456789***abcdefghij")
    }
}
