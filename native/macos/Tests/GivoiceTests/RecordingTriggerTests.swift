import XCTest
@testable import Givoice

final class RecordingTriggerTests: XCTestCase {
    func testLegacyAndMultipleBindings() {
        var settings = Settings()
        settings.shortcut = "right_command"
        XCTAssertEqual(settings.recordingShortcuts, ["right_command"])
        settings.shortcuts = ["right_command", "right_alt", "f8", "right_option"]
        XCTAssertEqual(settings.recordingShortcuts, ["right_command", "right_option", "f8"])
        settings.shortcuts = []
        XCTAssertEqual(settings.recordingShortcuts, ["right_command"])
    }
    func testOverlappingTriggersAndUnpairedRelease() {
        var state = RecordingTriggerState()
        XCTAssertTrue(state.accepts(code: 54, pressed: true))
        XCTAssertFalse(state.accepts(code: 100, pressed: true))
        XCTAssertFalse(state.accepts(code: 100, pressed: false))
        XCTAssertEqual(state.held, 54)
        XCTAssertTrue(state.accepts(code: 54, pressed: false))
        XCTAssertNil(state.held)
        XCTAssertFalse(state.accepts(code: 100, pressed: false))
        XCTAssertTrue(state.accepts(code: 100, pressed: true))
        XCTAssertTrue(state.accepts(code: 100, pressed: false))
    }
}
